// SPDX-License-Identifier: GPL-3.0-or-later
#include "profile_file.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>

namespace {

using akko::AdvancedType;

// The keymap's keys: the model's layer names in lower case ("default", "fn", "fn1").
QString layerKey(const akko::Model &model, int layer)
{
    return QString::fromStdString(model.layerNames[std::size_t(layer)]).toLower();
}

int layers(const akko::Model &model)
{
    return std::min(model.layerCount(), akko::kLayerCount);
}

struct TypeName {
    AdvancedType type;
    const char *name;
};
constexpr TypeName kTypes[] = {
    {AdvancedType::Toggle, "toggle"}, {AdvancedType::ModTap, "modTap"},         {AdvancedType::Dks, "dks"},
    {AdvancedType::Socd, "socd"},     {AdvancedType::MultiPoint, "multiPoint"}, {AdvancedType::Release, "release"},
};

QString keyName(std::uint16_t key)
{
    return QString::asprintf("%02x", key);
}

QString hexBytes(const std::vector<std::uint8_t> &bytes)
{
    QStringList parts;
    for (auto b : bytes)
        parts << QString::asprintf("%02x", b);
    return parts.join(' ');
}

QString rgbName(const std::array<std::uint8_t, 3> &rgb)
{
    return QString::asprintf("#%02x%02x%02x", rgb[0], rgb[1], rgb[2]);
}

// Thrown while reading a file: the refusal code and the detail.
struct Refused {
    QString refusal, detail;
};

[[noreturn]] void bad(const QString &detail)
{
    throw Refused{"badValue", detail};
}

QJsonObject object(const QJsonObject &o, const char *key)
{
    const auto v = o.value(QLatin1String(key));
    if (!v.isObject())
        bad(QStringLiteral("\"%1\" missing").arg(key));
    return v.toObject();
}

QJsonArray array(const QJsonObject &o, const char *key)
{
    const auto v = o.value(QLatin1String(key));
    if (!v.isArray())
        bad(QStringLiteral("\"%1\" missing").arg(key));
    return v.toArray();
}

int integer(const QJsonObject &o, const char *key, int max, const QString &where)
{
    const auto v = o.value(QLatin1String(key));
    const double d = v.toDouble(-1);
    if (!v.isDouble() || d != double(qint64(d)) || d < 0 || d > max)
        bad(QStringLiteral("%1: \"%2\" must be a whole number from 0 to %3").arg(where, key).arg(max));
    return int(d);
}

bool boolean(const QJsonObject &o, const char *key, const QString &where)
{
    const auto v = o.value(QLatin1String(key));
    if (!v.isBool())
        bad(QStringLiteral("%1: \"%2\" must be true or false").arg(where, key));
    return v.toBool();
}

std::uint16_t keyId(const QString &name, const QString &where)
{
    bool ok = false;
    const uint id = name.toUInt(&ok, 16);
    if (!ok || name.size() != 2 || id > 0xff)
        bad(QStringLiteral("%1: \"%2\" is not a key ID").arg(where, name));
    return std::uint16_t(id);
}

std::array<std::uint8_t, 3> rgb(const QJsonValue &v, const QString &where)
{
    const QString s = v.toString();
    bool ok = s.size() == 7 && s[0] == '#';
    const uint n = ok ? s.mid(1).toUInt(&ok, 16) : 0;
    if (!ok)
        bad(QStringLiteral("%1: colour must be #rrggbb").arg(where));
    return {std::uint8_t(n >> 16), std::uint8_t(n >> 8), std::uint8_t(n)};
}

std::vector<std::uint8_t> bytesOf(const QString &hex, const QString &where)
{
    std::vector<std::uint8_t> out;
    for (const auto &part : hex.split(' ', Qt::SkipEmptyParts)) {
        bool ok = false;
        const uint b = part.toUInt(&ok, 16);
        if (!ok || part.size() != 2)
            bad(QStringLiteral("%1: \"%2\" is not a hex byte").arg(where, part));
        out.push_back(std::uint8_t(b));
    }
    return out;
}

// JSON objects come back sorted by name: put keys back in the board's read order.
int readPosition(std::uint16_t key)
{
    const auto order = akko::keyReadOrder();
    return int(std::find(order.begin(), order.end(), key) - order.begin());
}

template <typename T, typename KeyOf>
void inReadOrder(std::vector<T> &entries, KeyOf keyOf)
{
    std::stable_sort(entries.begin(), entries.end(),
                     [&](const T &a, const T &b) { return readPosition(keyOf(a)) < readPosition(keyOf(b)); });
}

akko::ProfileData readData(const QJsonObject &root, const akko::Model &model)
{
    akko::ProfileData d;

    const auto name = root.value("name");
    if (name.isString())
        d.name = name.toString().toStdString();
    else if (!name.isNull())
        bad("\"name\" must be text or null");

    const auto l = object(root, "lighting");
    d.lighting[akko::Lighting::Effect] = std::uint8_t(integer(l, "effect", 255, "lighting"));
    d.lighting[akko::Lighting::ColorMode] = std::uint8_t(integer(l, "colorMode", 255, "lighting"));
    const auto c = rgb(l.value("color"), "lighting");
    d.lighting[akko::Lighting::Red] = c[0];
    d.lighting[akko::Lighting::Green] = c[1];
    d.lighting[akko::Lighting::Blue] = c[2];
    d.lighting[akko::Lighting::Brightness] = std::uint8_t(integer(l, "brightness", 255, "lighting"));
    d.lighting[akko::Lighting::Speed] = std::uint8_t(integer(l, "speed", 255, "lighting"));

    d.winKeyLock = boolean(root, "winKeyLock", "settings");

    const auto keymap = object(root, "keymap");
    for (int layer = 0; layer < layers(model); ++layer) {
        const QString key = layerKey(model, layer);
        const QString where = QStringLiteral("keymap %1").arg(key);
        const auto keys = object(keymap, key.toLatin1().constData());
        for (auto it = keys.begin(); it != keys.end(); ++it) {
            const auto action = akko::parseAction(it.value().toString().toStdString());
            if (!action)
                bad(QStringLiteral("%1: key %2: action must be 4 hex bytes").arg(where, it.key()));
            d.keymap[layer].push_back({keyId(it.key(), where), *action});
        }
    }

    const auto travel = object(root, "travel");
    for (auto it = travel.begin(); it != travel.end(); ++it) {
        const QString where = QStringLiteral("travel: key %1").arg(it.key());
        if (!it.value().isObject())
            bad(where + ": must be an object");
        const auto o = it.value().toObject();
        akko::KeyTravel t;
        t.key = keyId(it.key(), "travel");
        t.actuation = std::uint16_t(integer(o, "actuation", 0xffff, where));
        t.actuationTail = std::uint8_t(integer(o, "actuationTail", 0xff, where));
        t.rapidTrigger = boolean(o, "rapidTrigger", where);
        t.press = std::uint16_t(integer(o, "press", 0xffff, where));
        t.release = std::uint16_t(integer(o, "release", 0xffff, where));
        t.rapidTail = std::uint8_t(integer(o, "rapidTail", 0xff, where));
        t.deadZones = boolean(o, "deadZones", where);
        t.deadTop = std::uint16_t(integer(o, "deadTop", 0xffff, where));
        t.deadBottom = std::uint16_t(integer(o, "deadBottom", 0xffff, where));
        if (!model.topDeadZone) {  // as the board reads it back: no top dead zone, the switch follows the bottom
            t.deadTop = 0;
            t.deadZones = t.deadBottom != 0;
        }
        d.travel.push_back(t);
    }

    const auto colors = object(root, "colors");
    for (auto it = colors.begin(); it != colors.end(); ++it)
        d.colors.push_back({keyId(it.key(), "colors"), rgb(it.value(), "colors: key " + it.key())});

    for (const auto &v : array(root, "advanced")) {
        const auto o = v.toObject();
        const QString type = o.value("type").toString();
        const auto known = std::find_if(std::begin(kTypes), std::end(kTypes),
                                        [&](const TypeName &t) { return type == QLatin1String(t.name); });
        if (known == std::end(kTypes))
            bad(QStringLiteral("advanced keys: unknown type \"%1\"").arg(type));
        const auto payload = bytesOf(o.value("data").toString(), "advanced keys");
        const auto a = akko::decodeAdvanced(std::uint8_t(known->type), payload);
        if (!a)
            bad(QStringLiteral("advanced keys: a %1 record is too short").arg(type));
        d.advanced.push_back(*a);
    }

    for (const auto &v : array(root, "macros")) {
        const auto o = v.toObject();
        akko::Macro m;
        if (!o.value("name").isString())
            bad("macros: a name is missing");
        m.name = o.value("name").toString().toStdString();
        const QString where = QStringLiteral("macro \"%1\"").arg(o.value("name").toString());
        for (const auto &sv : array(o, "steps")) {
            const auto so = sv.toObject();
            akko::MacroStep s;
            s.press = boolean(so, "press", where);
            s.delayMs = std::uint16_t(integer(so, "delayMs", 0xffff, where));
            s.usage = std::uint8_t(integer(so, "usage", 0xff, where));
            s.kind = std::uint8_t(integer(so, "kind", 0x7f, where));
            m.steps.push_back(s);
        }
        d.macros.push_back(m);
    }

    for (auto &layer : d.keymap)
        inReadOrder(layer, [](const auto &e) { return e.first; });
    inReadOrder(d.travel, [](const akko::KeyTravel &t) { return t.key; });
    inReadOrder(d.colors, [](const akko::KeyColor &c) { return c.key; });
    return d;
}

}  // namespace

QString profileFileDevice(const akko::Model &model)
{
    return QString::asprintf("%04x:%04x", model.vendorId, model.productId);
}

namespace {

// The header both kinds of file start with.
QJsonObject header(const char *format, std::uint16_t firmware, const akko::Model &model)
{
    QJsonObject root;
    root["format"] = format;
    root["version"] = kProfileFileVersion;
    root["device"] = profileFileDevice(model);
    root["model"] = QString::fromStdString(model.id);
    root["firmware"] = firmware ? QString::fromStdString(akko::formatFirmware(firmware)) : QString();
    root["saved"] = QDateTime::currentDateTime().toString(Qt::ISODate);
    return root;
}

// One profile's fields, added to `root`.
void writeData(QJsonObject &root, const akko::ProfileData &d, const akko::Model &model)
{
    root["name"] = d.name ? QJsonValue(QString::fromStdString(*d.name)) : QJsonValue(QJsonValue::Null);

    const auto &l = d.lighting;
    root["lighting"] = QJsonObject{
        {"effect", l[akko::Lighting::Effect]},
        {"colorMode", l[akko::Lighting::ColorMode]},
        {"color", rgbName({l[akko::Lighting::Red], l[akko::Lighting::Green], l[akko::Lighting::Blue]})},
        {"brightness", l[akko::Lighting::Brightness]},
        {"speed", l[akko::Lighting::Speed]},
    };
    root["winKeyLock"] = d.winKeyLock;

    QJsonObject keymap;
    for (int layer = 0; layer < layers(model); ++layer) {
        QJsonObject keys;
        for (const auto &[key, action] : d.keymap[layer])
            keys[keyName(key)] = QString::fromStdString(akko::actionHex(action));
        keymap[layerKey(model, layer)] = keys;
    }
    root["keymap"] = keymap;

    QJsonObject travel;
    for (const auto &t : d.travel)
        travel[keyName(t.key)] = QJsonObject{
            {"actuation", t.actuation}, {"actuationTail", t.actuationTail},
            {"rapidTrigger", t.rapidTrigger}, {"press", t.press}, {"release", t.release}, {"rapidTail", t.rapidTail},
            {"deadZones", t.deadZones}, {"deadTop", t.deadTop}, {"deadBottom", t.deadBottom},
        };
    root["travel"] = travel;

    QJsonObject colors;
    for (const auto &c : d.colors)
        colors[keyName(c.key)] = rgbName(c.rgb);
    root["colors"] = colors;

    QJsonArray advanced;
    for (const auto &a : d.advanced) {
        const auto known = std::find_if(std::begin(kTypes), std::end(kTypes),
                                        [&](const TypeName &t) { return t.type == a.type; });
        if (known == std::end(kTypes))
            continue;  // None is never in a read
        advanced.append(QJsonObject{{"type", known->name}, {"data", hexBytes(akko::encodeAdvanced(a))}});
    }
    root["advanced"] = advanced;

    QJsonArray macros;
    for (const auto &m : d.macros) {
        QJsonArray steps;
        for (const auto &s : m.steps)
            steps.append(QJsonObject{{"press", s.press}, {"delayMs", s.delayMs}, {"usage", s.usage}, {"kind", s.kind}});
        macros.append(QJsonObject{{"name", QString::fromStdString(m.name)}, {"steps", steps}});
    }
    root["macros"] = macros;
}

// The header checks both kinds of file share: the root object, or a refusal.
std::optional<QJsonObject> checkedRoot(const QByteArray &bytes, const char *format, const akko::Model &model,
                                       QString *refusal, QString *detail)
{
    QJsonParseError error;
    const auto doc = QJsonDocument::fromJson(bytes, &error);
    if (!doc.isObject() || doc.object().value("format").toString() != QLatin1String(format)) {
        *refusal = "notProfile";
        *detail = error.error ? error.errorString() : QString();
        return std::nullopt;
    }
    const auto root = doc.object();
    if (root.value("device").toString() != profileFileDevice(model)) {
        const QString from = root.value("model").toString();
        const akko::Model *other = akko::findModel(from.toStdString());
        *refusal = "otherDevice";
        *detail = other ? QString::fromStdString(other->name) : root.value("device").toString();
        return std::nullopt;
    }
    const auto version = root.value("version");
    if (!version.isDouble() || version.toDouble() < 1 || version.toDouble() != double(version.toInt())) {
        *refusal = "notProfile";
        *detail = "no format version";
        return std::nullopt;
    }
    if (version.toInt() > kProfileFileVersion) {
        *refusal = "newerVersion";
        *detail = QString::number(version.toInt());
        return std::nullopt;
    }
    return root;
}

}  // namespace

QByteArray profileFileJson(const akko::ProfileData &d, int profile, std::uint16_t firmware, const akko::Model &model)
{
    QJsonObject root = header(kProfileFileFormat, firmware, model);
    root["profile"] = profile + 1;
    writeData(root, d, model);
    return QJsonDocument(root).toJson(QJsonDocument::Indented);
}

ProfileFileRead parseProfileFile(const QByteArray &bytes, const akko::Model &model)
{
    ProfileFileRead out;
    const auto root = checkedRoot(bytes, kProfileFileFormat, model, &out.refusal, &out.detail);
    if (!root)
        return out;
    try {
        return {readData(*root, model), {}, {}};
    } catch (const Refused &r) {
        return {std::nullopt, r.refusal, r.detail};
    }
}

namespace {

// Settings Magnetar learnt after the keyboard file existed: a file without one still loads, the
// setting unknown (KeyboardData::unknownSettings). Flags are true/false, the others numbers.
const std::pair<akko::BaseSetting, const char *> kLaterSettings[] = {
    {akko::BaseSetting::Debounce, "debounce"},         {akko::BaseSetting::WasdSwap, "wasdSwap"},
    {akko::BaseSetting::AntiMistouch, "antiMistouch"}, {akko::BaseSetting::RtStability, "rtStability"},
    {akko::BaseSetting::IdleSleepBt, "idleSleepBt"},   {akko::BaseSetting::IdleSleep24g, "idleSleep24g"},
    {akko::BaseSetting::DeepSleepBt, "deepSleepBt"},   {akko::BaseSetting::DeepSleep24g, "deepSleep24g"},
};

bool isFlag(akko::BaseSetting s)
{
    return s == akko::BaseSetting::WasdSwap || s == akko::BaseSetting::AntiMistouch;
}

}  // namespace

QByteArray keyboardFileJson(const akko::KeyboardData &d, std::uint16_t firmware, const akko::Model &model)
{
    QJsonObject root = header(kKeyboardFileFormat, firmware, model);
    root["active"] = d.active + 1;
    QJsonObject settings;
    if (model.has(akko::BaseSetting::PollingRate))
        settings["pollingRate"] = model.pollingRateHz(d.base.pollingRate);
    if (model.has(akko::BaseSetting::ComboOptimization))
        settings["comboOptimization"] = d.base.comboOptimization;
    if (model.has(akko::BaseSetting::AdaptiveCalibration))
        settings["adaptiveCalibration"] = d.base.adaptiveCalibration;
    for (const auto &[setting, key] : kLaterSettings) {
        if (!model.has(setting) || std::ranges::count(d.unknownSettings, setting))
            continue;
        const int value = akko::baseValue(d.base, setting);
        settings[QLatin1String(key)] = isFlag(setting) ? QJsonValue(value != 0) : QJsonValue(value);
    }
    root["settings"] = settings;
    QJsonArray profiles;
    for (const auto &p : d.profiles) {
        QJsonObject o;
        writeData(o, p, model);
        profiles.append(o);
    }
    root["profiles"] = profiles;
    return QJsonDocument(root).toJson(QJsonDocument::Indented);
}

KeyboardFileRead parseKeyboardFile(const QByteArray &bytes, const akko::Model &model)
{
    KeyboardFileRead out;
    const auto root = checkedRoot(bytes, kKeyboardFileFormat, model, &out.refusal, &out.detail);
    if (!root)
        return out;
    try {
        akko::KeyboardData d;
        const auto settings = object(*root, "settings");
        if (model.has(akko::BaseSetting::PollingRate)) {
            const int code = model.pollingRateCode(integer(settings, "pollingRate", 100000, "settings"));
            if (code < 0)
                bad("settings: no such polling rate");
            d.base.pollingRate = std::uint8_t(code);
        }
        if (model.has(akko::BaseSetting::ComboOptimization))
            d.base.comboOptimization = boolean(settings, "comboOptimization", "settings");
        if (model.has(akko::BaseSetting::AdaptiveCalibration))
            d.base.adaptiveCalibration = boolean(settings, "adaptiveCalibration", "settings");
        for (const auto &[setting, key] : kLaterSettings) {
            if (!model.has(setting))
                continue;
            if (!settings.contains(QLatin1String(key)))
                d.unknownSettings.push_back(setting);
            else if (isFlag(setting))
                akko::setBaseValue(d.base, setting, boolean(settings, key, "settings"));
            else
                akko::setBaseValue(d.base, setting, integer(settings, key, model.baseSettingMax(setting), "settings"));
        }
        const auto profiles = array(*root, "profiles");
        if (profiles.isEmpty() || profiles.size() > model.maxProfiles)
            bad(QStringLiteral("%1 profiles: %2 takes 1 to %3").arg(profiles.size())
                    .arg(QString::fromStdString(model.name)).arg(model.maxProfiles));
        for (qsizetype p = 0; p < profiles.size(); ++p) {
            if (!profiles[p].isObject())
                bad(QStringLiteral("profile %1 must be an object").arg(p + 1));
            try {
                d.profiles.push_back(readData(profiles[p].toObject(), model));
            } catch (const Refused &r) {
                bad(QStringLiteral("profile %1: %2").arg(p + 1).arg(r.detail));
            }
        }
        d.active = std::clamp(integer(*root, "active", 255, "file") - 1, 0, int(d.profiles.size()) - 1);
        out.data = std::move(d);
        return out;
    } catch (const Refused &r) {
        return {std::nullopt, r.refusal, r.detail};
    }
}
