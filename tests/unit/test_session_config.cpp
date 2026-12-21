// 5250ng - A modern IBM TN5250 terminal emulator                                                                                                                                                            
// Copyright (C) 2025-2026 Remi GASCOU (Podalirius)                                                                                                                                                          
//                                                                                                                                                                                                           
// This program is free software: you can redistribute it and/or modify                                                                                                                                      
// it under the terms of the GNU General Public License as published by                                                                                                                                      
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.                                                                                                                                                                       
//                                                                                                                                                                                                           
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program.  If not, see <https://www.gnu.org/licenses/>.

#include "session/config.h"
#include "session/manager.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QUuid>
#include <QtTest/QtTest>

using namespace session;

class TestSessionConfig : public QObject {
    Q_OBJECT

  private slots:
    void legacyMisadvertisedDbcsDevicesUseSupportedModels() {
        session::SessionConfig config;
        QVERIFY(config.fromJson({{"hostname", "example.invalid"}, {"deviceType", "IBM-5555-C01"}}));
        QCOMPARE(config.deviceType(), QStringLiteral("IBM-3179-2"));
        config.setDeviceType(QStringLiteral("ibm-5555-b01"));
        QCOMPARE(config.deviceType(), QStringLiteral("IBM-5291-1"));
        config.setDeviceType(QStringLiteral("custom-5250"));
        QCOMPARE(config.deviceType(), QStringLiteral("custom-5250"));
    }

    void init();
    void cleanup();

    void testInitialization();
    void defaultSessionKeepsAutomaticDeviceName();
    void testSettersGetters();
    void testValidation();
    void testSerialization();
    void testDeserialization();
    void testDeserializationRejectsOutOfRange();
    void testAllowInvalidCertificatesDefaultsOff();
    void testAllowInvalidCertificatesRoundTrip();
    void testMcpAllowedDefaultsOff();
    void testMcpAllowedRoundTrip();
    void testPcCommandPolicyDefaults();
    void terminalLinkPreferencesRoundTrip() {
        SessionConfig config;
        QVERIFY(config.fromJson({{"hostname", "example.invalid"}}));
        QVERIFY(!config.viewOptions().links.has_value());
        QVERIFY(config.linkOpenConfirm());
        config.setViewOption(&SessionViewOptions::links, true);
        config.setLinkOpenConfirm(false);
        SessionConfig copied(config);
        QVERIFY(!copied.linkOpenConfirm());
        SessionConfig assigned;
        assigned = copied;
        QVERIFY(!assigned.linkOpenConfirm());
        SessionConfig loaded;
        QVERIFY(loaded.fromJson(assigned.toJson()));
        QVERIFY(loaded.viewOptions().links.value_or(false));
        QVERIFY(!loaded.linkOpenConfirm());
    }
    void testPcCommandPolicyRoundTrip();
    void testPcCommandPolicyLegacyConfigCompat();
    void testStartupScriptOptionsDefaults();
    void testStartupScriptOptionsRoundTrip();
    void testConnectionOptionsDefaults();
    void testConnectionOptionsRoundTrip();
    void testSignOnOptionsRoundTrip();
    void kerberosProfilesDoNotPersistIbmPasswords() {
        SessionConfig config;
        QVERIFY(config.fromJson({{"hostname", "ibmi.example.test"}, {"kerberosSignOn", true},
                                 {"username", "IBMUSER"}, {"password", "old-password"}}));
        QVERIFY(config.signOnOptions().kerberos);
        QVERIFY(config.username().isEmpty());
        QVERIFY(config.password().isEmpty());
        config.setPassword("stale-password");
        const auto json = config.toJson();
        QVERIFY(json.value("kerberosSignOn").toBool());
        QVERIFY(!json.contains("password"));
        SessionConfig loaded;
        QVERIFY(loaded.fromJson(json));
        QVERIFY(loaded.signOnOptions().kerberos);
        QVERIFY(loaded.password().isEmpty());
    }
    void testConnectionOptionsOutOfRangeFallBack();
    void testDistinctNamesDoNotCollideOnDisk();
    void testLegacySessionFilenameLoads();
    void testSavedSessionPermissions();
    void testMatchReplaceDefaults();
    void testMatchReplaceRoundTrip();
    void testMatchReplaceMalformedValues();
    void testPortableSessionProfile();
    void testInvalidPortableSessionLeavesConfigIntact();

  private:
    SessionConfig *m_config;
};

void TestSessionConfig::init() { m_config = new SessionConfig(this); }

void TestSessionConfig::cleanup() {
    m_config->deleteLater();
    m_config = nullptr;
}

void TestSessionConfig::testInitialization() {
    QCOMPARE(m_config->name(), QString("New Session"));
    QCOMPARE(m_config->port(), static_cast<quint16>(23));
    QCOMPARE(m_config->useTLS(), false);
    QCOMPARE(m_config->deviceType(), QString("IBM-3179-2"));
    QCOMPARE(m_config->deviceName(), QString(""));
    QCOMPARE(m_config->screenRows(), 24);
    QCOMPARE(m_config->screenCols(), 80);
}

void TestSessionConfig::defaultSessionKeepsAutomaticDeviceName() {
    QStandardPaths::setTestModeEnabled(true);
    const SessionConfig defaults = SessionManager().defaultSession();
    QCOMPARE(defaults.deviceType(), QStringLiteral("IBM-3179-2"));
    QVERIFY(defaults.deviceName().isEmpty());
}

void TestSessionConfig::testSettersGetters() {
    m_config->setName("Test Session");
    QCOMPARE(m_config->name(), QString("Test Session"));

    m_config->setHostname("example.com");
    QCOMPARE(m_config->hostname(), QString("example.com"));

    m_config->setPort(992);
    QCOMPARE(m_config->port(), static_cast<quint16>(992));

    m_config->setUseTLS(true);
    QCOMPARE(m_config->useTLS(), true);

    m_config->setDeviceName("TEST5250");
    QCOMPARE(m_config->deviceName(), QString("TEST5250"));

    m_config->setScreenRows(27);
    QCOMPARE(m_config->screenRows(), 27);

    m_config->setScreenCols(132);
    QCOMPARE(m_config->screenCols(), 132);
}

void TestSessionConfig::testValidation() {
    // Empty config should be invalid
    SessionConfig empty;
    QVERIFY(!empty.isValid());

    // Valid config
    m_config->setName("Test");
    m_config->setHostname("example.com");
    m_config->setPort(23);
    m_config->setScreenRows(24);
    m_config->setScreenCols(80);
    QVERIFY(m_config->isValid());

    // Invalid: empty hostname
    m_config->setHostname("");
    QVERIFY(!m_config->isValid());

    // Invalid: port out of range
    m_config->setHostname("example.com");
    m_config->setPort(0);
    QVERIFY(!m_config->isValid());
}

void TestSessionConfig::testSerialization() {
    m_config->setName("Test Session");
    m_config->setHostname("example.com");
    m_config->setPort(992);
    m_config->setUseTLS(true);
    m_config->setDeviceName("TEST5250");
    m_config->setScreenRows(27);
    m_config->setScreenCols(132);

    QJsonObject json = m_config->toJson();

    QVERIFY(json.contains("name"));
    QVERIFY(json.contains("hostname"));
    QVERIFY(json.contains("port"));
    QVERIFY(json.contains("useTLS"));
    QVERIFY(json.contains("deviceName"));
    QVERIFY(json.contains("screenRows"));
    QVERIFY(json.contains("screenCols"));

    QCOMPARE(json["name"].toString(), QString("Test Session"));
    QCOMPARE(json["hostname"].toString(), QString("example.com"));
    QCOMPARE(json["port"].toInt(), 992);
    QCOMPARE(json["useTLS"].toBool(), true);
}

void TestSessionConfig::testDeserialization() {
    QJsonObject json;
    json["name"] = "Loaded Session";
    json["hostname"] = "test.example.com";
    json["port"] = 992;
    json["useTLS"] = true;
    json["deviceType"] = "IBM-3477-FC";
    json["deviceName"] = "MYTERM01";
    json["screenRows"] = 27;
    json["screenCols"] = 132;

    SessionConfig loaded;
    QVERIFY(loaded.fromJson(json));

    QCOMPARE(loaded.name(), QString("Loaded Session"));
    QCOMPARE(loaded.hostname(), QString("test.example.com"));
    QCOMPARE(loaded.port(), static_cast<quint16>(992));
    QCOMPARE(loaded.useTLS(), true);
    QCOMPARE(loaded.deviceType(), QString("IBM-3477-FC"));
    QCOMPARE(loaded.deviceName(), QString("MYTERM01"));
    QCOMPARE(loaded.screenRows(), 27);
    QCOMPARE(loaded.screenCols(), 132);
}

void TestSessionConfig::testDeserializationRejectsOutOfRange() {
    const auto makeBase = []() {
        QJsonObject base;
        base["name"] = "X";
        base["hostname"] = "h";
        base["port"] = 23;
        base["useTLS"] = false;
        base["deviceType"] = "IBM-3179-2";
        base["deviceName"] = "T";
        base["screenRows"] = 24;
        base["screenCols"] = 80;
        return base;
    };

    // Port out of range
    {
        QJsonObject j = makeBase();
        j["port"] = 70000;
        SessionConfig cfg;
        QVERIFY(!cfg.fromJson(j));
        QCOMPARE(cfg.port(), static_cast<quint16>(23));
    }
    {
        QJsonObject j = makeBase();
        j["port"] = 0;
        SessionConfig cfg;
        QVERIFY(!cfg.fromJson(j));
    }
    {
        QJsonObject j = makeBase();
        j["port"] = -1;
        SessionConfig cfg;
        QVERIFY(!cfg.fromJson(j));
    }
    // Rows out of range
    {
        QJsonObject j = makeBase();
        j["screenRows"] = 0;
        SessionConfig cfg;
        QVERIFY(!cfg.fromJson(j));
        QCOMPARE(cfg.screenRows(), 24);
    }
    {
        QJsonObject j = makeBase();
        j["screenRows"] = 500;
        SessionConfig cfg;
        QVERIFY(!cfg.fromJson(j));
    }
    // Cols out of range
    {
        QJsonObject j = makeBase();
        j["screenCols"] = 0;
        SessionConfig cfg;
        QVERIFY(!cfg.fromJson(j));
    }
    {
        QJsonObject j = makeBase();
        j["screenCols"] = 999;
        SessionConfig cfg;
        QVERIFY(!cfg.fromJson(j));
    }
    // Unknown code page
    {
        QJsonObject j = makeBase();
        j["codePage"] = 999999;
        SessionConfig cfg;
        QVERIFY(!cfg.fromJson(j));
    }
    // Sanity: the base with a known code page succeeds
    {
        QJsonObject j = makeBase();
        j["codePage"] = 37;
        SessionConfig cfg;
        QVERIFY(cfg.fromJson(j));
        QCOMPARE(cfg.codePage(), core::CodePage::ID::CP037);
    }
}

void TestSessionConfig::testAllowInvalidCertificatesDefaultsOff() {
    SessionConfig fresh;
    QVERIFY(!fresh.allowInvalidCertificates());

    QJsonObject json;
    json["name"] = "Secure";
    json["hostname"] = "example.com";
    json["port"] = 992;
    json["useTLS"] = true;
    json["deviceType"] = "IBM-3179-2";
    json["deviceName"] = "TERM";
    json["screenRows"] = 24;
    json["screenCols"] = 80;
    SessionConfig loaded;
    QVERIFY(loaded.fromJson(json));
    QVERIFY(!loaded.allowInvalidCertificates());

    QJsonObject out = loaded.toJson();
    QVERIFY(!out.contains("allowInvalidCertificates"));
}

void TestSessionConfig::testAllowInvalidCertificatesRoundTrip() {
    m_config->setName("Legacy AS400");
    m_config->setHostname("legacy.example.com");
    m_config->setPort(992);
    m_config->setUseTLS(true);
    m_config->setAllowInvalidCertificates(true);

    QJsonObject json = m_config->toJson();
    QCOMPARE(json.value("allowInvalidCertificates").toBool(), true);

    SessionConfig loaded;
    QVERIFY(loaded.fromJson(json));
    QCOMPARE(loaded.allowInvalidCertificates(), true);

    QJsonObject reset;
    reset["name"] = "Reset";
    reset["hostname"] = "a.example.com";
    reset["port"] = 23;
    reset["useTLS"] = false;
    reset["deviceType"] = "IBM-3179-2";
    reset["deviceName"] = "T";
    reset["screenRows"] = 24;
    reset["screenCols"] = 80;
    SessionConfig second;
    second.setAllowInvalidCertificates(true);
    QVERIFY(second.fromJson(reset));
    QVERIFY(!second.allowInvalidCertificates());
}

void TestSessionConfig::testMcpAllowedDefaultsOff() {
    SessionConfig fresh;
    fresh.setHostname("ibmi.example.com");
    QVERIFY(!fresh.mcpAllowed());
    QVERIFY(!fresh.toJson().contains("mcpAllowed"));

    // A non-boolean value is ignored rather than failing the load.
    QJsonObject json = fresh.toJson();
    json["mcpAllowed"] = "yes";
    SessionConfig loaded;
    QVERIFY(loaded.fromJson(json));
    QVERIFY(!loaded.mcpAllowed());
}

void TestSessionConfig::testMcpAllowedRoundTrip() {
    m_config->setName("Agent host");
    m_config->setHostname("ibmi.example.com");
    m_config->setMcpAllowed(true);

    QJsonObject json = m_config->toJson();
    QCOMPARE(json.value("mcpAllowed").toBool(), true);

    SessionConfig loaded;
    QVERIFY(loaded.fromJson(json));
    QVERIFY(loaded.mcpAllowed());

    SessionConfig copied(loaded);
    QVERIFY(copied.mcpAllowed());
    SessionConfig assigned;
    assigned = loaded;
    QVERIFY(assigned.mcpAllowed());

    // Loading a file without the key resets a previously set value.
    QJsonObject without = json;
    without.remove("mcpAllowed");
    QVERIFY(assigned.fromJson(without));
    QVERIFY(!assigned.mcpAllowed());
}

void TestSessionConfig::testPcCommandPolicyDefaults() {
    // The default for a fresh SessionConfig must be DenyAndAlert: never run a
    // host-issued PC command without explicit opt-in, but always make refused
    // attempts visible so the user knows a host tried.
    SessionConfig fresh;
    QCOMPARE(fresh.pcCommandPolicy(), PcCommandPolicy::DenyAndAlert);

    // A JSON object that does not carry the policy key must also resolve to
    // the default. This covers existing configs written by an earlier build
    // (where the field did not exist) and any third-party config that omits
    // the field entirely.
    QJsonObject json;
    json["name"] = "Default";
    json["hostname"] = "example.com";
    json["port"] = 23;
    json["useTLS"] = false;
    json["deviceType"] = "IBM-3179-2";
    json["deviceName"] = "T";
    json["screenRows"] = 24;
    json["screenCols"] = 80;
    SessionConfig loaded;
    QVERIFY(loaded.fromJson(json));
    QCOMPARE(loaded.pcCommandPolicy(), PcCommandPolicy::DenyAndAlert);

    // Round-tripping a config at the default must NOT write the policy key,
    // so existing config files do not gain a surprising new key on first save.
    QJsonObject out = loaded.toJson();
    QVERIFY(!out.contains("pcCommandPolicy"));
    QVERIFY(!out.contains("pcCommandEnabled"));
    QVERIFY(!out.contains("pcCommandConfirmEachTime"));
}

void TestSessionConfig::testPcCommandPolicyRoundTrip() {
    // Each non-default policy must round-trip through JSON with a stable
    // string tag, and the loader must parse that tag back to the same enum.
    struct Case {
        PcCommandPolicy policy;
        const char *expectedTag;
    };
    const Case cases[] = {
        {PcCommandPolicy::Deny,            "deny"},
        {PcCommandPolicy::AllowWithPrompt, "allowPrompt"},
        {PcCommandPolicy::AllowAlways,     "allowAlways"},
    };

    for (const auto &c : cases) {
        SessionConfig src;
        src.setName("Round-trip");
        src.setHostname("h.example.com");
        src.setPort(23);
        src.setPcCommandPolicy(c.policy);

        QJsonObject json = src.toJson();
        QVERIFY2(json.contains("pcCommandPolicy"), c.expectedTag);
        QCOMPARE(json.value("pcCommandPolicy").toString(), QString::fromLatin1(c.expectedTag));

        SessionConfig loaded;
        QVERIFY(loaded.fromJson(json));
        QCOMPARE(loaded.pcCommandPolicy(), c.policy);
    }

    // A subsequent fromJson with NO policy key must reset back to the default
    // — guards against a stale policy leaking across config loads.
    QJsonObject reset;
    reset["name"] = "Reset";
    reset["hostname"] = "a.example.com";
    reset["port"] = 23;
    reset["useTLS"] = false;
    reset["deviceType"] = "IBM-3179-2";
    reset["deviceName"] = "T";
    reset["screenRows"] = 24;
    reset["screenCols"] = 80;
    SessionConfig stale;
    stale.setPcCommandPolicy(PcCommandPolicy::AllowAlways);
    QVERIFY(stale.fromJson(reset));
    QCOMPARE(stale.pcCommandPolicy(), PcCommandPolicy::DenyAndAlert);

    // Unknown policy strings must fall back to the safe default rather than
    // silently mapping to Deny — the alert path makes the bad value visible.
    QJsonObject unknown = reset;
    unknown["pcCommandPolicy"] = "totallyMadeUp";
    SessionConfig recovered;
    recovered.setPcCommandPolicy(PcCommandPolicy::AllowAlways);
    QVERIFY(recovered.fromJson(unknown));
    QCOMPARE(recovered.pcCommandPolicy(), PcCommandPolicy::DenyAndAlert);
}

void TestSessionConfig::testPcCommandPolicyLegacyConfigCompat() {
    // Configs written by the earlier draft of this PR carried a pair of
    // booleans (pcCommandEnabled + pcCommandConfirmEachTime). The loader must
    // still understand them so users who saved a config against that build
    // do not silently revert to the default after upgrade.
    QJsonObject base;
    base["name"] = "Legacy";
    base["hostname"] = "legacy.example.com";
    base["port"] = 23;
    base["useTLS"] = false;
    base["deviceType"] = "IBM-3179-2";
    base["deviceName"] = "T";
    base["screenRows"] = 24;
    base["screenCols"] = 80;

    {
        // pcCommandEnabled=true with no confirm flag -> AllowWithPrompt.
        QJsonObject j = base;
        j["pcCommandEnabled"] = true;
        SessionConfig cfg;
        QVERIFY(cfg.fromJson(j));
        QCOMPARE(cfg.pcCommandPolicy(), PcCommandPolicy::AllowWithPrompt);
    }
    {
        // pcCommandEnabled=true, pcCommandConfirmEachTime=false -> AllowAlways.
        QJsonObject j = base;
        j["pcCommandEnabled"] = true;
        j["pcCommandConfirmEachTime"] = false;
        SessionConfig cfg;
        QVERIFY(cfg.fromJson(j));
        QCOMPARE(cfg.pcCommandPolicy(), PcCommandPolicy::AllowAlways);
    }
    {
        // pcCommandEnabled=false (or absent) -> DenyAndAlert default. The old
        // build's "Deny silently" lands on the new "Deny and alert" default
        // intentionally — making refused attempts visible is the new floor.
        QJsonObject j = base;
        j["pcCommandEnabled"] = false;
        SessionConfig cfg;
        QVERIFY(cfg.fromJson(j));
        QCOMPARE(cfg.pcCommandPolicy(), PcCommandPolicy::DenyAndAlert);
    }
    {
        // The new policy key wins over the legacy bools when both are present.
        QJsonObject j = base;
        j["pcCommandEnabled"] = true;
        j["pcCommandConfirmEachTime"] = false;
        j["pcCommandPolicy"] = "deny";
        SessionConfig cfg;
        QVERIFY(cfg.fromJson(j));
        QCOMPARE(cfg.pcCommandPolicy(), PcCommandPolicy::Deny);
    }
}

void TestSessionConfig::testDistinctNamesDoNotCollideOnDisk() {
    QStandardPaths::setTestModeEnabled(true);

    const QString base = QStringLiteral("collision-")
                         + QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QString firstName = base + QStringLiteral("/profile");
    const QString secondName = base + QStringLiteral("?profile");

    SessionConfig first;
    first.setName(firstName);
    first.setHostname(QStringLiteral("first.example.com"));
    SessionConfig second;
    second.setName(secondName);
    second.setHostname(QStringLiteral("second.example.com"));

    SessionManager writer;
    QVERIFY(writer.saveSession(first));
    QVERIFY(writer.saveSession(second));

    SessionManager reader;
    QVERIFY(reader.sessionExists(firstName));
    QVERIFY(reader.sessionExists(secondName));

    SessionConfig loadedFirst;
    SessionConfig loadedSecond;
    QVERIFY(reader.loadSession(firstName, loadedFirst));
    QVERIFY(reader.loadSession(secondName, loadedSecond));
    QCOMPARE(loadedFirst.hostname(), QStringLiteral("first.example.com"));
    QCOMPARE(loadedSecond.hostname(), QStringLiteral("second.example.com"));

    QVERIFY(reader.deleteSession(firstName));
    QVERIFY(reader.deleteSession(secondName));
}

void TestSessionConfig::testLegacySessionFilenameLoads() {
    QStandardPaths::setTestModeEnabled(true);

    const QString name = QStringLiteral("legacy profile ")
                         + QUuid::createUuid().toString(QUuid::WithoutBraces);
    SessionConfig legacy;
    legacy.setName(name);
    legacy.setHostname(QStringLiteral("legacy.example.com"));

    QString legacyBase = name;
    legacyBase.replace(QRegularExpression("[^a-zA-Z0-9_-]"), "_");
    const QString sessionsDir = QStandardPaths::writableLocation(
                                    QStandardPaths::AppDataLocation)
                                + QStringLiteral("/sessions");
    QVERIFY(QDir().mkpath(sessionsDir));
    QFile file(sessionsDir + QStringLiteral("/") + legacyBase
               + QStringLiteral(".json"));
    QVERIFY(file.open(QIODevice::WriteOnly));
    QVERIFY(file.write(QJsonDocument(legacy.toJson()).toJson()) > 0);
    file.close();

    SessionManager reader;
    QVERIFY(reader.sessionExists(name));
    SessionConfig loaded;
    QVERIFY(reader.loadSession(name, loaded));
    QCOMPARE(loaded.hostname(), QStringLiteral("legacy.example.com"));
    QVERIFY(reader.deleteSession(name));
}

void TestSessionConfig::testSavedSessionPermissions() {
    QStandardPaths::setTestModeEnabled(true);

    const QString name = QStringLiteral("permission-test-")
                         + QUuid::createUuid().toString(QUuid::WithoutBraces);
    SessionConfig config;
    config.setName(name);
    config.setHostname(QStringLiteral("example.com"));
    config.setPassword(QStringLiteral("secret"));

    SessionManager manager;
    const QDir sessionsDir(QStandardPaths::writableLocation(
                               QStandardPaths::AppDataLocation)
                           + QStringLiteral("/sessions"));
    const QStringList filesBefore =
        sessionsDir.entryList({QStringLiteral("*.json")}, QDir::Files);
    QVERIFY(manager.saveSession(config));

    QStringList newFiles =
        sessionsDir.entryList({QStringLiteral("*.json")}, QDir::Files);
    for (const QString &existingFile : filesBefore) {
        newFiles.removeAll(existingFile);
    }
    QCOMPARE(newFiles.size(), 1);

    const QFileInfo fileInfo(sessionsDir.filePath(newFiles.constFirst()));
    QVERIFY(fileInfo.exists());

    const QFileDevice::Permissions permissions = fileInfo.permissions();
    QVERIFY(permissions.testFlag(QFileDevice::ReadOwner));
    QVERIFY(permissions.testFlag(QFileDevice::WriteOwner));
#ifdef Q_OS_UNIX
    const QFileDevice::Permissions nonOwnerPermissions =
        QFileDevice::ReadGroup | QFileDevice::WriteGroup
        | QFileDevice::ExeGroup | QFileDevice::ReadOther
        | QFileDevice::WriteOther | QFileDevice::ExeOther;
    QCOMPARE(permissions & nonOwnerPermissions, QFileDevice::Permissions{});
#endif

    QVERIFY(manager.deleteSession(name));
}

// Make the enum visible to QCOMPARE's diagnostics (the registration is only
// for nicer failure messages — equality already works on plain enums).
Q_DECLARE_METATYPE(PcCommandPolicy)

void TestSessionConfig::testStartupScriptOptionsDefaults() {
    QCOMPARE(m_config->startupScriptLinked(), false);
    QCOMPARE(m_config->startupScriptTrigger(), StartupScriptTrigger::AfterConnect);
    QCOMPARE(m_config->startupScriptOnReconnect(), true);

    // Defaults stay out of the JSON so existing session files are unchanged
    m_config->setHostname("host.example.com");
    m_config->setStartupScriptSource("PRESS ENTER\n");
    m_config->setStartupScriptName("login.5250script");
    QJsonObject json = m_config->toJson();
    QVERIFY(!json.contains("startupScriptPath"));
    QVERIFY(!json.contains("startupScriptLinked"));
    QVERIFY(!json.contains("startupScriptTrigger"));
    QVERIFY(!json.contains("startupScriptOnReconnect"));
}

void TestSessionConfig::testSignOnOptionsRoundTrip() {
    using tn5250::client::PasswordSubstitute;
    tn5250::client::SignOnOptions options{PasswordSubstitute::Sha512, "TESTLIB", "TESTMENU", "TESTPGM", "USB"};
    m_config->setHostname("host.example.com");
    const auto legacy = m_config->toJson();
    QVERIFY(!legacy.contains("passwordSubstitute"));
    m_config->setSignOnOptions(options);

    SessionConfig loaded;
    QVERIFY(loaded.fromJson(m_config->toJson()));
    SessionConfig copy(loaded);
    SessionConfig assigned;
    assigned = copy;
    QCOMPARE(assigned.signOnOptions().passwordSubstitute, PasswordSubstitute::Sha512);
    QCOMPARE(assigned.signOnOptions().currentLibrary, options.currentLibrary);
    QCOMPARE(assigned.signOnOptions().initialMenu, options.initialMenu);
    QCOMPARE(assigned.signOnOptions().initialProgram, options.initialProgram);
    QCOMPARE(assigned.signOnOptions().keyboardType, options.keyboardType);

    QVERIFY(assigned.fromJson(legacy));
    QCOMPARE(assigned.signOnOptions().passwordSubstitute, PasswordSubstitute::Des);
    QVERIFY(assigned.signOnOptions().currentLibrary.isEmpty());
    QVERIFY(assigned.signOnOptions().initialMenu.isEmpty());
    QVERIFY(assigned.signOnOptions().initialProgram.isEmpty());
    QVERIFY(assigned.signOnOptions().keyboardType.isEmpty());
}

void TestSessionConfig::testStartupScriptOptionsRoundTrip() {
    m_config->setName("Scripted");
    m_config->setHostname("host.example.com");
    m_config->setStartupScriptSource("PRESS ENTER\n");
    m_config->setStartupScriptName("login.5250script");
    m_config->setStartupScriptPath("/tmp/login.5250script");
    m_config->setStartupScriptLinked(true);
    m_config->setStartupScriptTrigger(StartupScriptTrigger::FirstScreen);
    m_config->setStartupScriptOnReconnect(false);

    QJsonObject json = m_config->toJson();
    SessionConfig loaded;
    QVERIFY(loaded.fromJson(json));
    QCOMPARE(loaded.startupScriptPath(), QString("/tmp/login.5250script"));
    QCOMPARE(loaded.startupScriptLinked(), true);
    QCOMPARE(loaded.startupScriptTrigger(), StartupScriptTrigger::FirstScreen);
    QCOMPARE(loaded.startupScriptOnReconnect(), false);

    SessionConfig copy(loaded);
    QCOMPARE(copy.startupScriptPath(), loaded.startupScriptPath());
    QCOMPARE(copy.startupScriptLinked(), true);
    QCOMPARE(copy.startupScriptTrigger(), StartupScriptTrigger::FirstScreen);
    QCOMPARE(copy.startupScriptOnReconnect(), false);

    // Unknown trigger values fall back to the default
    json["startupScriptTrigger"] = "sometime";
    SessionConfig unknown;
    QVERIFY(unknown.fromJson(json));
    QCOMPARE(unknown.startupScriptTrigger(), StartupScriptTrigger::AfterConnect);
}

void TestSessionConfig::testConnectionOptionsDefaults() {
    QCOMPARE(m_config->connectTimeoutSeconds(), 30);
    QCOMPARE(m_config->keepaliveIntervalSeconds(), 30);
    QCOMPARE(m_config->autoReconnect(), false);
    QCOMPARE(m_config->autoReconnectDelaySeconds(), 5);
    QCOMPARE(m_config->autoReconnectMaxAttempts(), 5);
    QVERIFY(m_config->tlsCaCertificateFile().isEmpty());
    QVERIFY(m_config->tlsClientCertificateFile().isEmpty());
    QVERIFY(m_config->tlsClientKeyFile().isEmpty());

    // Defaults stay out of the JSON so existing session files are unchanged
    m_config->setHostname("host.example.com");
    QJsonObject json = m_config->toJson();
    for (const char *key : {"connectTimeout", "keepaliveInterval", "autoReconnect",
                            "autoReconnectDelay", "autoReconnectMaxAttempts",
                            "tlsCaCertificateFile", "tlsClientCertificateFile",
                            "tlsClientKeyFile"})
        QVERIFY2(!json.contains(key), key);
}

void TestSessionConfig::testConnectionOptionsRoundTrip() {
    m_config->setName("Tuned");
    m_config->setHostname("host.example.com");
    m_config->setConnectTimeoutSeconds(90);
    m_config->setKeepaliveIntervalSeconds(0);
    m_config->setAutoReconnect(true);
    m_config->setAutoReconnectDelaySeconds(15);
    m_config->setAutoReconnectMaxAttempts(0);
    m_config->setTlsCaCertificateFile("/etc/ca.pem");
    m_config->setTlsClientCertificateFile("/home/u/client.pem");
    m_config->setTlsClientKeyFile("/home/u/client.key");

    SessionConfig loaded;
    QVERIFY(loaded.fromJson(m_config->toJson()));
    SessionConfig copy(loaded);
    SessionConfig assigned;
    assigned = loaded;
    for (const SessionConfig *c : {&loaded, &copy, &assigned}) {
        QCOMPARE(c->connectTimeoutSeconds(), 90);
        QCOMPARE(c->keepaliveIntervalSeconds(), 0);
        QCOMPARE(c->autoReconnect(), true);
        QCOMPARE(c->autoReconnectDelaySeconds(), 15);
        QCOMPARE(c->autoReconnectMaxAttempts(), 0);
        QCOMPARE(c->tlsCaCertificateFile(), QString("/etc/ca.pem"));
        QCOMPARE(c->tlsClientCertificateFile(), QString("/home/u/client.pem"));
        QCOMPARE(c->tlsClientKeyFile(), QString("/home/u/client.key"));
    }
}

void TestSessionConfig::testConnectionOptionsOutOfRangeFallBack() {
    m_config->setHostname("host.example.com");
    QJsonObject json = m_config->toJson();
    json["connectTimeout"] = 1;          // below minimum
    json["keepaliveInterval"] = -5;
    json["autoReconnect"] = "yes";       // wrong type
    json["autoReconnectDelay"] = 100000;
    json["autoReconnectMaxAttempts"] = 1000;

    SessionConfig loaded;
    QVERIFY(loaded.fromJson(json));
    QCOMPARE(loaded.connectTimeoutSeconds(), 30);
    QCOMPARE(loaded.keepaliveIntervalSeconds(), 30);
    QCOMPARE(loaded.autoReconnect(), false);
    QCOMPARE(loaded.autoReconnectDelaySeconds(), 5);
    QCOMPARE(loaded.autoReconnectMaxAttempts(), 5);
}

// Issue #462: Match & Replace rules and the toggle are kept with the session
void TestSessionConfig::testMatchReplaceDefaults() {
    m_config->setHostname("host.example.com");
    QCOMPARE(m_config->matchReplaceEnabled(), false);
    QVERIFY(m_config->matchReplaceRules().isEmpty());
    QVERIFY(!m_config->toJson().contains("matchReplace"));
}

void TestSessionConfig::testMatchReplaceRoundTrip() {
    m_config->setName("Rules");
    m_config->setHostname("host.example.com");
    core::MatchReplaceRule plain;
    plain.pattern = "QSYSOPR";
    plain.replacement = "Operator";
    core::MatchReplaceRule regex;
    regex.pattern = "CPF(\\d{4})";
    regex.replacement = "Error \\1";
    regex.isRegex = true;
    regex.caseSensitive = true;
    regex.enabled = false;
    m_config->setMatchReplaceRules({plain, regex});
    m_config->setMatchReplaceEnabled(true);

    SessionConfig loaded;
    QVERIFY(loaded.fromJson(m_config->toJson()));
    SessionConfig copy(loaded);
    SessionConfig assigned;
    assigned = loaded;
    for (const SessionConfig *c : {&loaded, &copy, &assigned}) {
        QCOMPARE(c->matchReplaceEnabled(), true);
        const auto rules = c->matchReplaceRules();
        QCOMPARE(rules.size(), 2);
        QCOMPARE(rules[0].pattern, QString("QSYSOPR"));
        QCOMPARE(rules[0].replacement, QString("Operator"));
        QCOMPARE(rules[0].isRegex, false);
        QCOMPARE(rules[0].caseSensitive, false);
        QCOMPARE(rules[0].enabled, true);
        QCOMPARE(rules[1].pattern, QString("CPF(\\d{4})"));
        QCOMPARE(rules[1].replacement, QString("Error \\1"));
        QCOMPARE(rules[1].isRegex, true);
        QCOMPARE(rules[1].caseSensitive, true);
        QCOMPARE(rules[1].enabled, false);
    }

    // Rules kept while the toggle is off are still saved
    m_config->setMatchReplaceEnabled(false);
    QVERIFY(loaded.fromJson(m_config->toJson()));
    QCOMPARE(loaded.matchReplaceEnabled(), false);
    QCOMPARE(loaded.matchReplaceRules().size(), 2);

    // A file without the key clears what an earlier load put in the object
    SessionConfig bare;
    bare.setName("Bare");
    bare.setHostname("host.example.com");
    QVERIFY(loaded.fromJson(bare.toJson()));
    QCOMPARE(loaded.matchReplaceEnabled(), false);
    QVERIFY(loaded.matchReplaceRules().isEmpty());
}

void TestSessionConfig::testMatchReplaceMalformedValues() {
    m_config->setHostname("host.example.com");
    QJsonObject json = m_config->toJson();
    QJsonObject rule;
    rule["pattern"] = "A";
    rule["regex"] = "yes"; // wrong type
    json["matchReplace"] = QJsonObject{{"enabled", "on"}, {"rules", QJsonArray{rule, 42, "x"}}};
    SessionConfig loaded;
    QVERIFY(loaded.fromJson(json));
    QCOMPARE(loaded.matchReplaceEnabled(), false);
    QCOMPARE(loaded.matchReplaceRules().size(), 1);
    QCOMPARE(loaded.matchReplaceRules()[0].isRegex, false);

    json["matchReplace"] = "not an object";
    QVERIFY(loaded.fromJson(json));
    QVERIFY(loaded.matchReplaceRules().isEmpty());
}

void TestSessionConfig::testPortableSessionProfile() {
    QStandardPaths::setTestModeEnabled(true);
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString name = "portable-" + QUuid::createUuid().toString(QUuid::Id128);
    m_config->setName(name);
    m_config->setHostname("example.com");
    m_config->setPort(992);
    m_config->setUseTLS(true);
    m_config->setCodePage(core::CodePage::ID::CP500);
    m_config->setDeviceType("IBM-3477-FC");
    m_config->setDeviceName("WORKSTATION");
    m_config->setScreenRows(27);
    m_config->setScreenCols(132);
    m_config->setUsername("USER");
    m_config->setPassword("stored-password");
    m_config->setSessionVariables({{"PRIVATE", "saved-value"}});
    m_config->setStartupScriptSource("TYPE \"embedded-text\"");
    m_config->setStartupScriptPath("/original/startup.5250script");
    m_config->setTlsCaCertificateFile("/original/ca.pem");
    m_config->setTlsClientCertificateFile("/original/client.pem");
    m_config->setTlsClientKeyFile("/original/key.pem");
    m_config->setMcpAllowed(true);
    m_config->setAllowInvalidCertificates(true);
    m_config->setPcCommandPolicy(PcCommandPolicy::AllowAlways);
    m_config->setLinkOpenConfirm(false);

    SessionManager manager;
    QVERIFY(manager.saveSession(*m_config));
    const auto cleanup = qScopeGuard([&] { manager.deleteSession(name); });
    const QString path = directory.filePath("export.json");
    QString error;
    QVERIFY2(manager.exportSession(name, path, error), qPrintable(error));
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const auto exported = QJsonDocument::fromJson(file.readAll()).object();
    file.close();
    for (const char *privateField : {"username", "password", "sessionVariables",
                                     "startupScriptSource", "mcpAllowed",
                                     "allowInvalidCertificates", "pcCommandPolicy", "linkOpenConfirm"}) {
        QVERIFY(!exported.contains(QLatin1String(privateField)));
    }

    // Ordinary profile JSON can be imported too, with local settings removed.
    for (const QString &source : {path, directory.filePath("original.json")}) {
        if (source != path) {
            QFile original(source);
            QVERIFY(original.open(QIODevice::WriteOnly));
            QVERIFY(original.write(QJsonDocument(m_config->toJson()).toJson()) > 0);
        }
        SessionConfig imported;
        QStringList dependencies;
        QVERIFY2(SessionManager::readImportedSession(source, imported, dependencies, error),
                 qPrintable(error));
        QCOMPARE(imported.name(), name);
        QCOMPARE(imported.hostname(), QString("example.com"));
        QCOMPARE(imported.port(), quint16(992));
        QVERIFY(imported.useTLS());
        QCOMPARE(imported.codePage(), core::CodePage::ID::CP500);
        QCOMPARE(imported.deviceType(), QString("IBM-3477-FC"));
        QCOMPARE(imported.deviceName(), QString("WORKSTATION"));
        QCOMPARE(imported.screenRows(), 27);
        QCOMPARE(imported.screenCols(), 132);
        QVERIFY(imported.username().isEmpty());
        QVERIFY(imported.password().isEmpty());
        QVERIFY(imported.sessionVariables().isEmpty());
        QVERIFY(imported.startupScriptSource().isEmpty());
        QVERIFY(imported.startupScriptPath().isEmpty());
        QVERIFY(imported.tlsCaCertificateFile().isEmpty());
        QVERIFY(imported.tlsClientCertificateFile().isEmpty());
        QVERIFY(imported.tlsClientKeyFile().isEmpty());
        QVERIFY(!imported.mcpAllowed());
        QVERIFY(!imported.allowInvalidCertificates());
        QCOMPARE(imported.pcCommandPolicy(), PcCommandPolicy::DenyAndAlert);
        QVERIFY(imported.linkOpenConfirm());
        QCOMPARE(dependencies, (QStringList{
            "Startup script: /original/startup.5250script",
            "TLS CA certificate: /original/ca.pem",
            "TLS client certificate: /original/client.pem",
            "TLS client key: /original/key.pem"
        }));
    }
}

void TestSessionConfig::testInvalidPortableSessionLeavesConfigIntact() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath("import.json");
    m_config->setName("existing");
    m_config->setHostname("localhost");
    for (const QByteArray &contents : {
             QByteArray("{broken"),
             QByteArray(R"({"name":"replacement","hostname":"example.com","port":70000})"),
             QByteArray(R"({"name":"replacement","hostname":"example.com","useTLS":"true"})")
         }) {
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(contents), contents.size());
        file.close();

        QString error;
        QStringList dependencies;
        QVERIFY(!SessionManager::readImportedSession(path, *m_config, dependencies, error));
        QVERIFY(!error.isEmpty());
        QCOMPARE(m_config->name(), QString("existing"));
        QCOMPARE(m_config->hostname(), QString("localhost"));
    }
}

QTEST_MAIN(TestSessionConfig)
#include "test_session_config.moc"
