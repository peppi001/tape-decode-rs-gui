#pragma once

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryFile>

namespace portable {

inline bool enabled()
{
#ifdef Q_OS_WIN
    return QFileInfo(QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("portable.mode"))).isFile();
#else
    return false;
#endif
}

inline QString root()
{
    return QCoreApplication::applicationDirPath();
}

inline QString dataDir()
{
    return enabled() ? QDir(root()).filePath(QStringLiteral("config"))
                     : QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
}

inline QString presetDir()
{
    return enabled() ? QDir(root()).filePath(QStringLiteral("profiles"))
                     : QDir(dataDir()).filePath(QStringLiteral("presets"));
}

// Configure before any application QSettings instance is created. Both scopes
// stay inside the portable folder; never silently fall back to the registry.
inline bool configure()
{
    if (!enabled())
        return true;
    for (const QString &path : {dataDir(), presetDir()}) {
        if (!QDir().mkpath(path))
            return false;
        QTemporaryFile probe(QDir(path).filePath(QStringLiteral(".write-test-XXXXXX")));
        if (!probe.open())
            return false;
    }
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, dataDir());
    QSettings::setPath(QSettings::IniFormat, QSettings::SystemScope, dataDir());
    return true;
}

} // namespace portable
