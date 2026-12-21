// 5250ng - A modern IBM TN5250 terminal emulator
// Copyright (C) 2025-2026 Remi GASCOU (Podalirius)
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ui/main_window.h"
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QProcess>
#include <QPushButton>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QTimer>

void MainWindow::onOpenConsole() {
    QSettings settings;
    const auto jarKey = QStringLiteral("Console/acsJar");
    const auto systemKey = QStringLiteral("Console/acsSystem");
    QString defaultSystem = settings.value(systemKey).toString();
    if (defaultSystem.isEmpty() && m_activeIndex >= 0 && m_activeIndex < m_sessions.size())
        defaultSystem = m_sessions[m_activeIndex]->config.hostname();

    QDialog dialog(this);
    dialog.setWindowTitle(tr("IBM i Console"));
    auto *layout = new QFormLayout(&dialog);
    auto *instructions = new QLabel(tr("Enter the system name from IBM i Access Client Solutions. "
                                        "The console uses that system's LAN or HMC configuration."), &dialog);
    instructions->setWordWrap(true);
    layout->addRow(instructions);

    auto *system = new QLineEdit(defaultSystem, &dialog);
    system->setObjectName("acsConsoleSystem");
    layout->addRow(tr("&ACS system"), system);

    auto *jarPath = new QLineEdit(settings.value(jarKey).toString(), &dialog);
    jarPath->setObjectName("acsConsoleJar");
    auto *browse = new QPushButton(tr("Browse…"), &dialog);
    auto *pathRow = new QHBoxLayout;
    pathRow->addWidget(jarPath);
    pathRow->addWidget(browse);
    layout->addRow(tr("&ACS bundle"), pathRow);
    connect(browse, &QPushButton::clicked, &dialog, [&] {
        const QString path = QFileDialog::getOpenFileName(&dialog, tr("Select IBM i Access Client Solutions"),
            jarPath->text(), tr("ACS bundle (acsbundle.jar);;Java archives (*.jar)"));
        if (!path.isEmpty())
            jarPath->setText(path);
    });

    auto *error = new QLabel(&dialog);
    error->setObjectName("acsConsoleStatus");
    error->setTextFormat(Qt::PlainText);
    error->setWordWrap(true);
    layout->addRow(error);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Open | QDialogButtonBox::Cancel, &dialog);
    layout->addRow(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    QProcess check;
    check.setProcessChannelMode(QProcess::MergedChannels);
    QTimer checkDeadline;
    checkDeadline.setSingleShot(true);
    QString requestedSystem;
    QString requestedBundle;
    bool timedOut = false;
    const auto setChecking = [&](bool checking) {
        buttons->button(QDialogButtonBox::Open)->setEnabled(!checking);
        system->setEnabled(!checking);
        jarPath->setEnabled(!checking);
        browse->setEnabled(!checking);
    };
    connect(&checkDeadline, &QTimer::timeout, &dialog, [&] {
        timedOut = true;
        check.kill();
    });
    connect(&check, &QProcess::errorOccurred, &dialog, [&](QProcess::ProcessError failure) {
        if (failure == QProcess::FailedToStart) {
            checkDeadline.stop();
            setChecking(false);
            error->setText(tr("Java could not start: %1").arg(check.errorString()));
        }
    });
    connect(&check, &QProcess::finished, &dialog, [&](int exitCode, QProcess::ExitStatus exitStatus) {
        checkDeadline.stop();
        setChecking(false);
        if (timedOut) {
            error->setText(tr("Timed out checking the ACS installation."));
            return;
        }
        const auto output = QString::fromLocal8Bit(check.readAll()).trimmed();
        static const QRegularExpression version(QStringLiteral(R"(\b\d+\.\d+\.\d+(?:\.\d+)?\b)"));
        if (exitStatus != QProcess::NormalExit || exitCode != 0 || !version.match(output).hasMatch()) {
            error->setText(tr("Could not check the ACS bundle. Select IBM i Access Client Solutions 1.1.9.5 or later.\n%1")
                           .arg(output.left(320)));
            return;
        }
        const QStringList args{QStringLiteral("-jar"), requestedBundle,
                               QStringLiteral("/PLUGIN=console"), QStringLiteral("/SYSTEM=") + requestedSystem};
        if (!QProcess::startDetached(check.program(), args, check.workingDirectory())) {
            error->setText(tr("Could not start IBM i Access Client Solutions."));
            return;
        }
        settings.setValue(jarKey, requestedBundle);
        settings.setValue(systemKey, requestedSystem);
        dialog.accept();
    });

    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        const QString name = system->text().trimmed();
        const QFileInfo jar(jarPath->text().trimmed());
        if (name.isEmpty()) {
            error->setText(tr("Enter an ACS system name."));
            system->setFocus();
            return;
        }
        if (!jar.isFile() || !jar.isReadable()) {
            error->setText(tr("Select a readable acsbundle.jar from your ACS installation."));
            jarPath->setFocus();
            return;
        }
        const auto javaHome = qEnvironmentVariable("JAVA_HOME");
        QString java;
        if (!javaHome.isEmpty())
            java = QStandardPaths::findExecutable(QStringLiteral("java"), {QDir(javaHome).filePath("bin")});
        if (java.isEmpty())
            java = QStandardPaths::findExecutable(QStringLiteral("java"));
        if (java.isEmpty()) {
            error->setText(tr("Java could not be found. Install the Java runtime used by IBM i Access Client Solutions."));
            return;
        }

        requestedSystem = name;
        requestedBundle = jar.absoluteFilePath();
        timedOut = false;
        error->setText(tr("Checking the ACS installation…"));
        setChecking(true);
        check.setWorkingDirectory(jar.absolutePath());
        checkDeadline.start(10000);
        check.start(java, {QStringLiteral("-jar"), requestedBundle, QStringLiteral("/PLUGIN=checkversion")});
    });
    dialog.setMinimumWidth(440);
    dialog.exec();
    // QProcess destruction can emit finished while tearing down an active
    // preflight. The dialog's callbacks capture local state.
    check.disconnect(&dialog);
    checkDeadline.stop();
    if (check.state() != QProcess::NotRunning)
        check.kill();
}
