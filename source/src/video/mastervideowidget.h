#include "video/mastervideowidget.h"

#include <QApplication>
#include <QCameraInfo>
#include <QCheckBox>
#include <QColorDialog>
#include <QDateTime>
#include <QDesktopWidget>
#include <QDialog>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFontComboBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPainterPath>
#include <QRandomGenerator>
#include <QScreen>
#include <QSettings>
#include <QSpinBox>
#include <QStandardPaths>
#include <QUrl>
#include <QVBoxLayout>
#include <cmath>

#include "video/videodecoder.h"

// ============================================================================
// ProjectorWindow Implementation
// ============================================================================
ProjectorWindow::ProjectorWindow(MasterVideoWidget* pMaster, QWidget* parent)
        : QWidget(parent),
          m_pMaster(pMaster) {
    setWindowTitle(QStringLiteral("PhoenixVJ — Master Projector Output"));
    setAttribute(Qt::WA_OpaquePaintEvent);
    setStyleSheet(QStringLiteral("background-color: black;"));
    resize(1280, 720);
}

void ProjectorWindow::paintEvent(QPaintEvent* event) {
    Q_UNUSED(event);
    QPainter painter(this);
    painter.fillRect(rect(), Qt::black);
    if (m_pMaster) {
        m_pMaster->renderComposite(painter, rect(), true);
    }
}

void ProjectorWindow::mouseDoubleClickEvent(QMouseEvent* event) {
    Q_UNUSED(event);
    if (!m_isCustomFullScreen) {
        m_savedGeometry = geometry();
        m_isCustomFullScreen = true;
        setWindowFlags(Qt::Window | Qt::FramelessWindowHint);
        QScreen* scr = QApplication::screenAt(mapToGlobal(rect().center()));
        if (!scr) {
            scr = QApplication::primaryScreen();
        }
        if (scr) {
            setGeometry(scr->geometry());
        }
        showFullScreen();
    } else {
        m_isCustomFullScreen = false;
        setWindowFlags(Qt::Window);
        if (m_savedGeometry.isValid()) {
            setGeometry(m_savedGeometry);
        } else {
            resize(1280, 720);
        }
        show();
        raise();
        activateWindow();
    }
}

void ProjectorWindow::closeEvent(QCloseEvent* event) {
    emit windowClosed();
    QWidget::closeEvent(event);
}

// ============================================================================
// MasterVideoWidget Constructor & Destructor
// ============================================================================
MasterVideoWidget::MasterVideoWidget(QWidget* parent)
        : QWidget(parent) {
    setAttribute(Qt::WA_OpaquePaintEvent);
    setMouseTracking(true);
    setToolTip(QStringLiteral("Double-click: Pop out Projector | Right-click: Options | Drag overlays to move"));

    m_pCrossfader = new ControlProxy(ConfigKey("[Master]", "crossfader"), this);
    m_pVol1 = new ControlProxy(ConfigKey("[Channel1]", "volume"), this);
    m_pVol2 = new ControlProxy(ConfigKey("[Channel2]", "volume"), this);
    m_pPlay1 = new ControlProxy(ConfigKey("[Channel1]", "play"), this);
    m_pPlay2 = new ControlProxy(ConfigKey("[Channel2]", "play"), this);
    m_pBeatActive1 = new ControlProxy(ConfigKey("[Channel1]", "beat_active"), this);
    m_pBeatActive2 = new ControlProxy(ConfigKey("[Channel2]", "beat_active"), this);

    m_pTransitionControl = new ControlObject(ConfigKey("[Video]", "transition_mode"));
    m_pUpfaderPreviewControl = new ControlObject(ConfigKey("[Video]", "upfader_preview"));
    m_pCueTransitionControl = new ControlObject(ConfigKey("[Video]", "cue_transition"));
    m_pAutoPlayControl = new ControlObject(ConfigKey("[Video]", "auto_play"));
    m_pRandomTransitionControl = new ControlObject(ConfigKey("[Video]", "random_transition"));
    m_pRandomSweepControl = new ControlObject(ConfigKey("[Video]", "random_sweep"));
    m_pBeatSyncControl = new ControlObject(ConfigKey("[Video]", "beat_sync"));
    m_pCameraSourceControl = new ControlObject(ConfigKey("[Video]", "camera_source"));
    m_pLowerThirdControl = new ControlObject(ConfigKey("[Video]", "lower_third"));
    m_pOverlayControl = new ControlObject(ConfigKey("[Video]", "overlay"));
    m_pRgbSplashControl = new ControlObject(ConfigKey("[Video]", "rgb_splash"));

    m_pAutoPlayControl->set(m_autoPlayEnabled ? 1.0 : 0.0);

    m_pTransitionControl->connectValueChangeRequest(this, [this](double v) {
        int idx = qBound(0, static_cast<int>(v), 7);
        setTransitionMode(static_cast<TransitionMode>(idx));
    });
    m_pCueTransitionControl->connectValueChangeRequest(this, [this](double v) {
        m_cueTransition = (v > 0.5);
        syncToolbarStates();
    });
    m_pAutoPlayControl->connectValueChangeRequest(this, [this](double v) {
        m_autoPlayEnabled = (v > 0.5);
        syncToolbarStates();
    });
    m_pRandomTransitionControl->connectValueChangeRequest(this, [this](double v) {
        m_randomTransition = (v > 0.5);
        syncToolbarStates();
    });
    m_pRandomSweepControl->connectValueChangeRequest(this, [this](double v) {
        m_randomSweepTransition = (v > 0.5);
        syncToolbarStates();
    });
    m_pBeatSyncControl->connectValueChangeRequest(this, [this](double v) {
        m_beatSyncEnabled = (v > 0.5);
        syncToolbarStates();
    });
    m_pCameraSourceControl->connectValueChangeRequest(this, [this](double v) {
        int src = static_cast<int>(v);
        if (src <= 0) {
            stopCameraDevice();
        } else if (src == 1 || src == 2) {
            startUsbCamera(src - 1);
        } else if (src == 3) {
            startWifiCamera(m_wifiCamUrl);
        }
        syncToolbarStates();
    });
    m_pLowerThirdControl->connectValueChangeRequest(this, [this](double v) {
        m_lowerThirdEnabled = (v > 0.5);
        syncToolbarStates();
        update();
    });
    m_pOverlayControl->connectValueChangeRequest(this, [this](double v) {
        m_overlayEnabled = (v > 0.5);
        syncToolbarStates();
        update();
    });
    m_pRgbSplashControl->connectValueChangeRequest(this, [this](double v) {
        m_rgbSplashEnabled = (v > 0.5);
        syncToolbarStates();
        update();
    });

    m_pNetManager = new QNetworkAccessManager(this);

    m_pPromoLoopTimer = new QTimer(this);
    connect(m_pPromoLoopTimer, &QTimer::timeout, this, &MasterVideoWidget::onPromoLoopTimeout);

    loadOverlaySettings();
    buildQuickToolbar();
    setupUniqueButtonContextMenus();

    QTimer* renderTimer = new QTimer(this);
    connect(renderTimer, &QTimer::timeout, this, [this]() {
        if (m_autoFadeActive) {
            m_autoFadeProgress += 16.0 / qMax(100, m_fadeDurationMs);
            if (m_autoFadeProgress >= 1.0) {
                m_autoFadeProgress = 1.0;
                m_autoFadeActive = false;
            }
            double val = m_autoFadeStart + (m_autoFadeTarget - m_autoFadeStart) * m_autoFadeProgress;
            if (m_pCrossfader) {
                m_pCrossfader->set(val);
            }
        }

        if (m_beatSyncEnabled) {
            bool b1 = m_pBeatActive1 && m_pBeatActive1->get() > 0.5;
            bool b2 = m_pBeatActive2 && m_pBeatActive2->get() > 0.5;
            bool anyBeat = b1 || b2;
            if (anyBeat && !m_wasBeatActive) {
                m_beatCounter++;
                if (m_beatCounter >= m_beatsPerTransition) {
                    m_beatCounter = 0;
                    triggerAutoTransition();
                }
            }
            m_wasBeatActive = anyBeat;
        }

        if (m_rgbSplashEnabled) {
            m_rgbPhase = (m_rgbPhase + 4) % 360;
        }

        update();
        if (m_pProjectorWindow && m_pProjectorWindow->isVisible()) {
            m_pProjectorWindow->update();
        }
    });
    renderTimer->start(16);
}

MasterVideoWidget::~MasterVideoWidget() {
    stopCameraDevice();
    if (m_pFfmpegProcess) {
        if (m_pFfmpegProcess->state() == QProcess::Running) {
            m_pFfmpegProcess->closeWriteChannel();
            m_pFfmpegProcess->waitForFinished(1500);
            m_pFfmpegProcess->kill();
        }
        delete m_pFfmpegProcess;
        m_pFfmpegProcess = nullptr;
    }
    if (m_pProjectorWindow) {
        m_pProjectorWindow->close();
        delete m_pProjectorWindow;
        m_pProjectorWindow = nullptr;
    }
    delete m_pTransitionControl;
    delete m_pUpfaderPreviewControl;
    delete m_pCueTransitionControl;
    delete m_pAutoPlayControl;
    delete m_pRandomTransitionControl;
    delete m_pRandomSweepControl;
    delete m_pBeatSyncControl;
    delete m_pCameraSourceControl;
    delete m_pLowerThirdControl;
    delete m_pOverlayControl;
    delete m_pRgbSplashControl;
}

void MasterVideoWidget::setupUniqueButtonContextMenus() {
    auto bindRightClick = [](QWidget* btn, std::function<void(const QPoint&)> handler) {
        if (!btn) {
            return;
        }
        btn->setContextMenuPolicy(Qt::CustomContextMenu);
        QObject::disconnect(btn, &QWidget::customContextMenuRequested, nullptr, nullptr);
        QObject::connect(btn, &QWidget::customContextMenuRequested, btn, [btn, handler](const QPoint& pos) {
            handler(btn->mapToGlobal(pos));
        });
    };

    const QString menuStyle = QStringLiteral(
            "QMenu { background-color: #16161D; color: #EAEAEF; border: 1px solid #3C3C48; font-size: 11px; }"
            "QMenu::item { padding: 5px 14px; }"
            "QMenu::item:selected { background-color: #E85D04; color: #FFFFFF; }");

    bindRightClick(m_pBtnTransitionDropdown, [this, menuStyle](const QPoint& globalPos) {
        QMenu menu(this);
        menu.setStyleSheet(menuStyle);
        const QStringList modes = {
                QStringLiteral("Mix"), QStringLiteral("Wipe Horizontal"), QStringLiteral("Wipe Vertical"),
                QStringLiteral("Cut"), QStringLiteral("Zoom"), QStringLiteral("Luma Fade"),
                QStringLiteral("Slide Push"), QStringLiteral("RGB Glitch")};
        for (int i = 0; i < modes.size(); ++i) {
            QAction* act = menu.addAction(modes[i]);
            act->setCheckable(true);
            act->setChecked(static_cast<int>(m_transition) == i);
            connect(act, &QAction::triggered, this, [this, i]() {
                setTransitionMode(static_cast<TransitionMode>(i));
                syncToolbarStates();
            });
        }
        menu.exec(globalPos);
    });

    bindRightClick(m_pBtnFadeNow, [this, menuStyle](const QPoint& globalPos) {
        QMenu menu(this);
        menu.setStyleSheet(menuStyle);
        QAction* randAct = menu.addAction(QStringLiteral("Random Transition Each Fade"));
        randAct->setCheckable(true);
        randAct->setChecked(m_randomTransition);
        connect(randAct, &QAction::triggered, this, [this](bool checked) {
            m_randomTransition = checked;
            if (m_pRandomTransitionControl) {
                m_pRandomTransitionControl->set(checked ? 1.0 : 0.0);
            }
        });

        QAction* beatAct = menu.addAction(QStringLiteral("Beat-Sync Auto Transition"));
        beatAct->setCheckable(true);
        beatAct->setChecked(m_beatSyncEnabled);
        connect(beatAct, &QAction::triggered, this, [this](bool checked) {
            m_beatSyncEnabled = checked;
            if (m_pBeatSyncControl) {
                m_pBeatSyncControl->set(checked ? 1.0 : 0.0);
            }
        });
        menu.exec(globalPos);
    });

    bindRightClick(m_pBtnCamDropdown, [this, menuStyle](const QPoint& globalPos) {
        QMenu menu(this);
        menu.setStyleSheet(menuStyle);
        QAction* offAct = menu.addAction(QStringLiteral("Camera Off"));
        connect(offAct, &QAction::triggered, this, [this]() {
            stopCameraDevice();
            syncToolbarStates();
        });
        QAction* usb1Act = menu.addAction(QStringLiteral("USB / Built-in Camera 1"));
        connect(usb1Act, &QAction::triggered, this, [this]() {
            startUsbCamera(0);
            syncToolbarStates();
        });
        QAction* wifiAct = menu.addAction(QStringLiteral("Wi-Fi IP Camera Stream..."));
        connect(wifiAct, &QAction::triggered, this, [this]() {
            bool ok = false;
            QString url = QInputDialog::getText(this, QStringLiteral("Wi-Fi Camera URL"),
                    QStringLiteral("MJPEG Stream URL:"), QLineEdit::Normal, m_wifiCamUrl, &ok);
            if (ok && !url.trimmed().isEmpty()) {
                startWifiCamera(url.trimmed());
                syncToolbarStates();
            }
        });
        QAction* pipAct = menu.addAction(QStringLiteral("Picture-in-Picture (PiP) Mode"));
        pipAct->setCheckable(true);
        pipAct->setChecked(m_cameraPipMode);
        connect(pipAct, &QAction::triggered, this, [this](bool checked) {
            m_cameraPipMode = checked;
            update();
        });
        menu.exec(globalPos);
    });

    bindRightClick(m_pBtnLowerThird, [this, menuStyle](const QPoint& globalPos) {
        QMenu menu(this);
        menu.setStyleSheet(menuStyle);
        QAction* editAct = menu.addAction(QStringLiteral("Edit Lower-Third Text..."));
        connect(editAct, &QAction::triggered, this, &MasterVideoWidget::editLowerThirdText);
        menu.exec(globalPos);
    });

    bindRightClick(m_pBtnRgbSplash, [this, menuStyle](const QPoint& globalPos) {
        QMenu menu(this);
        menu.setStyleSheet(menuStyle);
        QAction* editAct = menu.addAction(QStringLiteral("Edit RGB Splash Text..."));
        connect(editAct, &QAction::triggered, this, &MasterVideoWidget::editSplashText);
        menu.exec(globalPos);
    });

    bindRightClick(m_pBtnOtaSocial, [this, menuStyle](const QPoint& globalPos) {
        QMenu menu(this);
        menu.setStyleSheet(menuStyle);
        for (int i = 0; i < m_otaOverlay.profiles.size(); ++i) {
            QAction* act = menu.addAction(QStringLiteral("Trigger: ") + m_otaOverlay.profiles[i].displayName);
            connect(act, &QAction::triggered, this, [this, i]() {
                triggerSocialOverlay(i);
            });
        }
        menu.addSeparator();
        QAction* hideAct = menu.addAction(QStringLiteral("Hide Active Banner"));
        connect(hideAct, &QAction::triggered, this, [this]() {
            m_otaOverlay.socialVisible = false;
            update();
        });
        QAction* mgrAct = menu.addAction(QStringLiteral("Open OTA & Watermark Manager..."));
        connect(mgrAct, &QAction::triggered, this, &MasterVideoWidget::openOverlayManagerDialog);
        menu.exec(globalPos);
    });
}
// ============================================================================
// Split Pillar-Box Toolbars (Build, Geometry & State Sync)
// ============================================================================
void MasterVideoWidget::buildQuickToolbar() {
    auto createBar = [this](const QString& objName) {
        QWidget* bar = new QWidget(this);
        bar->setObjectName(objName);
        bar->setAttribute(Qt::WA_StyledBackground, true);
        bar->setStyleSheet(QStringLiteral(
                "QWidget { background-color: rgba(16, 16, 22, 200); border: 1px solid #32323E; border-radius: 6px; }"
                "QPushButton { background-color: #22222C; color: #EAEAEF; border: 1px solid #3C3C4A; border-radius: 4px; "
                "padding: 4px 6px; font-size: 10px; font-weight: bold; }"
                "QPushButton:hover { background-color: #2E2E3B; border-color: #E85D04; }"
                "QPushButton:checked { background-color: #E85D04; color: #FFFFFF; border-color: #FF7B29; }"));
        QVBoxLayout* layout = new QVBoxLayout(bar);
        layout->setContentsMargins(4, 4, 4, 4);
        layout->setSpacing(4);
        return bar;
    };

    if (!m_pLeftToolbar) {
        m_pLeftToolbar = createBar(QStringLiteral("LeftQuickToolbar"));
        QVBoxLayout* lLayout = qobject_cast<QVBoxLayout*>(m_pLeftToolbar->layout());

        m_pBtnTransitionDropdown = new QPushButton(QStringLiteral("MIX v"), m_pLeftToolbar);
        connect(m_pBtnTransitionDropdown, &QPushButton::clicked, this, [this]() {
            int nextMode = (static_cast<int>(m_transition) + 1) % 8;
            setTransitionMode(static_cast<TransitionMode>(nextMode));
            syncToolbarStates();
        });

        m_pBtnFadeNow = new QPushButton(QStringLiteral("FADE"), m_pLeftToolbar);
        connect(m_pBtnFadeNow, &QPushButton::clicked, this, &MasterVideoWidget::triggerAutoTransition);

        m_pBtnProjector = new QPushButton(QStringLiteral("OUT"), m_pLeftToolbar);
        m_pBtnProjector->setCheckable(true);
        connect(m_pBtnProjector, &QPushButton::clicked, this, &MasterVideoWidget::toggleProjectorWindow);

        m_pBtnRec = new QPushButton(QStringLiteral("REC"), m_pLeftToolbar);
        m_pBtnRec->setCheckable(true);

        lLayout->addWidget(m_pBtnTransitionDropdown);
        lLayout->addWidget(m_pBtnFadeNow);
        lLayout->addWidget(m_pBtnProjector);
        lLayout->addWidget(m_pBtnRec);
        lLayout->addStretch(1);
    }

    if (!m_pRightToolbar) {
        m_pRightToolbar = createBar(QStringLiteral("RightQuickToolbar"));
        QVBoxLayout* rLayout = qobject_cast<QVBoxLayout*>(m_pRightToolbar->layout());

        m_pBtnCamDropdown = new QPushButton(QStringLiteral("CAM v"), m_pRightToolbar);
        m_pBtnCamDropdown->setCheckable(true);
        connect(m_pBtnCamDropdown, &QPushButton::clicked, this, [this]() {
            if (m_cameraSource == 0) {
                startUsbCamera(0);
            } else {
                stopCameraDevice();
            }
            syncToolbarStates();
        });

        m_pBtnLowerThird = new QPushButton(QStringLiteral("L3RD"), m_pRightToolbar);
        m_pBtnLowerThird->setCheckable(true);
        connect(m_pBtnLowerThird, &QPushButton::toggled, this, [this](bool on) {
            m_lowerThirdEnabled = on;
            if (m_pLowerThirdControl) {
                m_pLowerThirdControl->set(on ? 1.0 : 0.0);
            }
            update();
        });

        m_pBtnOverlay = new QPushButton(QStringLiteral("OVL"), m_pRightToolbar);
        m_pBtnOverlay->setCheckable(true);
        connect(m_pBtnOverlay, &QPushButton::toggled, this, [this](bool on) {
            m_overlayEnabled = on;
            if (m_pOverlayControl) {
                m_pOverlayControl->set(on ? 1.0 : 0.0);
            }
            update();
        });

        m_pBtnRgbSplash = new QPushButton(QStringLiteral("RGB"), m_pRightToolbar);
        m_pBtnRgbSplash->setCheckable(true);
        connect(m_pBtnRgbSplash, &QPushButton::toggled, this, [this](bool on) {
            m_rgbSplashEnabled = on;
            if (m_pRgbSplashControl) {
                m_pRgbSplashControl->set(on ? 1.0 : 0.0);
            }
            update();
        });

        m_pBtnOtaSocial = new QPushButton(QStringLiteral("OTA"), m_pRightToolbar);
        m_pBtnOtaSocial->setCheckable(true);
        connect(m_pBtnOtaSocial, &QPushButton::clicked, this, &MasterVideoWidget::openOverlayManagerDialog);

        rLayout->addWidget(m_pBtnCamDropdown);
        rLayout->addWidget(m_pBtnLowerThird);
        rLayout->addWidget(m_pBtnOverlay);
        rLayout->addWidget(m_pBtnRgbSplash);
        rLayout->addWidget(m_pBtnOtaSocial);
        rLayout->addStretch(1);
    }

    updateToolbarGeometry();
    syncToolbarStates();
}

void MasterVideoWidget::updateToolbarGeometry() {
    const int barWidth = 96;
    const int margin = 4;
    const int barHeight = qMax(130, height() - (margin * 2));
    const bool visible = m_toolbarPinned || underMouse();

    if (m_pLeftToolbar) {
        m_pLeftToolbar->setGeometry(margin, margin, barWidth, barHeight);
        m_pLeftToolbar->setVisible(visible);
    }
    if (m_pRightToolbar) {
        m_pRightToolbar->setGeometry(
                qMax(margin, width() - barWidth - margin),
                margin,
                barWidth,
                barHeight);
        m_pRightToolbar->setVisible(visible);
    }
}

void MasterVideoWidget::syncToolbarStates() {
    if (m_pBtnTransitionDropdown) {
        const QStringList labels = {
                QStringLiteral("MIX v"), QStringLiteral("WIPE H"), QStringLiteral("WIPE V"),
                QStringLiteral("CUT v"), QStringLiteral("ZOOM v"), QStringLiteral("LUMA v"),
                QStringLiteral("SLIDE v"), QStringLiteral("GLITCH")};
        int idx = qBound(0, static_cast<int>(m_transition), labels.size() - 1);
        m_pBtnTransitionDropdown->setText(labels[idx]);
    }
    if (m_pBtnProjector) {
        m_pBtnProjector->setChecked(m_pProjectorWindow && m_pProjectorWindow->isVisible());
    }
    if (m_pBtnRec) {
        m_pBtnRec->setChecked(m_isRecording);
    }
    if (m_pBtnCamDropdown) {
        m_pBtnCamDropdown->setChecked(m_cameraSource > 0);
        m_pBtnCamDropdown->setText(m_cameraSource == 3 ? QStringLiteral("WIFI v")
                : (m_cameraSource > 0 ? QStringLiteral("USB v") : QStringLiteral("CAM v")));
    }
    if (m_pBtnLowerThird) {
        m_pBtnLowerThird->setChecked(m_lowerThirdEnabled);
    }
    if (m_pBtnOverlay) {
        m_pBtnOverlay->setChecked(m_overlayEnabled);
    }
    if (m_pBtnRgbSplash) {
        m_pBtnRgbSplash->setChecked(m_rgbSplashEnabled);
    }
    if (m_pBtnOtaSocial) {
        m_pBtnOtaSocial->setChecked(m_otaOverlay.socialVisible || m_otaOverlay.logoVisible);
    }
}

// ============================================================================
// Projector Window & Transitions
// ============================================================================
void MasterVideoWidget::toggleProjectorWindow() {
    if (!m_pProjectorWindow) {
        m_pProjectorWindow = new ProjectorWindow(this);
        connect(m_pProjectorWindow, &ProjectorWindow::windowClosed, this, [this]() {
            syncToolbarStates();
        });
    }
    if (m_pProjectorWindow->isVisible()) {
        m_pProjectorWindow->hide();
    } else {
        m_pProjectorWindow->show();
        m_pProjectorWindow->raise();
        m_pProjectorWindow->activateWindow();
    }
    syncToolbarStates();
}

void MasterVideoWidget::setTransitionMode(TransitionMode mode) {
    m_transition = mode;
    if (m_pTransitionControl) {
        m_pTransitionControl->set(static_cast<double>(static_cast<int>(mode)));
    }
    syncToolbarStates();
    update();
}

void MasterVideoWidget::triggerAutoTransition() {
    if (m_randomTransition) {
        int nextMode = QRandomGenerator::global()->bounded(8);
        setTransitionMode(static_cast<TransitionMode>(nextMode));
    }
    double current = m_pCrossfader ? m_pCrossfader->get() : 0.0;
    m_autoFadeStart = current;
    m_autoFadeTarget = (current < 0.0) ? 1.0 : -1.0;
    m_autoFadeProgress = 0.0;
    m_autoFadeActive = true;
}

// ============================================================================
// USB & Wi-Fi Camera Capture
// ============================================================================
void MasterVideoWidget::startUsbCamera(int deviceIndex) {
    stopCameraDevice();
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
    const QList<QCameraInfo> cameras = QCameraInfo::availableCameras();
    if (deviceIndex < 0 || deviceIndex >= cameras.size()) {
        qWarning() << "[PhoenixVJ] Invalid USB camera index:" << deviceIndex << "Available:" << cameras.size();
        return;
    }
    m_pUsbCamera = new QCamera(cameras.at(deviceIndex), this);
    m_pUsbImageCapture = new QCameraImageCapture(m_pUsbCamera, this);
    m_pUsbImageCapture->setCaptureDestination(QCameraImageCapture::CaptureToBuffer);
    connect(m_pUsbImageCapture, &QCameraImageCapture::imageCaptured, this, [this](int, const QImage& preview) {
        if (!preview.isNull()) {
            m_latestCameraFrame = preview;
            update();
        }
    });
    m_pUsbCamera->setCaptureMode(QCamera::CaptureStillImage);
    m_pUsbCamera->start();

    if (!m_pUsbCaptureTimer) {
        m_pUsbCaptureTimer = new QTimer(this);
        connect(m_pUsbCaptureTimer, &QTimer::timeout, this, [this]() {
            if (m_pUsbCamera && m_pUsbImageCapture &&
                    m_pUsbCamera->status() == QCamera::ActiveStatus &&
                    m_pUsbImageCapture->isReadyForCapture()) {
                m_pUsbImageCapture->capture();
            }
        });
    }
    m_pUsbCaptureTimer->start(33);
    m_latestCameraFrame = QImage();
    m_cameraSource = (deviceIndex == 0) ? 1 : 2;
    if (m_pCameraSourceControl) {
        m_pCameraSourceControl->set(static_cast<double>(m_cameraSource));
    }
    syncToolbarStates();
    update();
#else
    Q_UNUSED(deviceIndex);
#endif
}

void MasterVideoWidget::startWifiCamera(const QString& streamUrl) {
    stopCameraDevice();
    m_wifiCamUrl = streamUrl;
    m_mjpegBuffer.clear();

    QNetworkRequest request{QUrl(streamUrl)};
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    m_pWifiCamReply = m_pNetManager->get(request);

    connect(m_pWifiCamReply, &QNetworkReply::readyRead, this, [this]() {
        if (!m_pWifiCamReply) {
            return;
        }
        m_mjpegBuffer.append(m_pWifiCamReply->readAll());
        while (true) {
            int start = m_mjpegBuffer.indexOf("\xFF\xD8");
            if (start < 0) {
                m_mjpegBuffer.clear();
                break;
            }
            int end = m_mjpegBuffer.indexOf("\xFF\xD9", start + 2);
            if (end < 0) {
                if (start > 0) {
                    m_mjpegBuffer.remove(0, start);
                }
                break;
            }
            QByteArray jpegData = m_mjpegBuffer.mid(start, end - start + 2);
            m_mjpegBuffer.remove(0, end + 2);
            QImage frame;
            if (frame.loadFromData(jpegData, "JPEG")) {
                m_latestCameraFrame = frame;
                update();
            }
        }
    });

    m_cameraSource = 3;
    if (m_pCameraSourceControl) {
        m_pCameraSourceControl->set(3.0);
    }
    syncToolbarStates();
}

void MasterVideoWidget::stopCameraDevice() {
    if (m_pUsbCaptureTimer) {
        m_pUsbCaptureTimer->stop();
    }
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
    if (m_pUsbImageCapture) {
        delete m_pUsbImageCapture;
        m_pUsbImageCapture = nullptr;
    }
#endif
    if (m_pUsbCamera) {
        m_pUsbCamera->stop();
        delete m_pUsbCamera;
        m_pUsbCamera = nullptr;
    }
    if (m_pWifiCamReply) {
        m_pWifiCamReply->abort();
        m_pWifiCamReply->deleteLater();
        m_pWifiCamReply = nullptr;
    }
    m_mjpegBuffer.clear();
    m_latestCameraFrame = QImage();
    m_cameraSource = 0;
    if (m_pCameraSourceControl) {
        m_pCameraSourceControl->set(0.0);
    }
}
// ============================================================================
// Canvas Helper & Composite Video Renderer
// ============================================================================
namespace {
QRect compute16x9Canvas(const QRect& bounds) {
    if (!bounds.isValid() || bounds.width() <= 0 || bounds.height() <= 0) {
        return bounds;
    }
    const double targetAspect = 16.0 / 9.0;
    const double currentAspect = static_cast<double>(bounds.width()) / bounds.height();
    int w = bounds.width();
    int h = bounds.height();
    if (currentAspect > targetAspect) {
        w = static_cast<int>(h * targetAspect);
    } else {
        h = static_cast<int>(w / targetAspect);
    }
    const int x = bounds.left() + (bounds.width() - w) / 2;
    const int y = bounds.top() + (bounds.height() - h) / 2;
    return QRect(x, y, w, h);
}
} // namespace

void MasterVideoWidget::drawCentered(QPainter& painter, const QRect& targetRect, const QImage& img, double opacity) {
    if (img.isNull() || opacity <= 0.001 || !targetRect.isValid()) {
        return;
    }
    painter.save();
    painter.setOpacity(qBound(0.0, opacity, 1.0));
    QImage scaled = img.scaled(targetRect.size(), Qt::KeepAspectRatio, Qt::SmoothTransformation);
    const int x = targetRect.left() + (targetRect.width() - scaled.width()) / 2;
    const int y = targetRect.top() + (targetRect.height() - scaled.height()) / 2;
    painter.drawImage(x, y, scaled);
    painter.restore();
}

void MasterVideoWidget::renderComposite(QPainter& painter, const QRect& targetRect, bool isProjectorOutput) {
    painter.fillRect(targetRect, Qt::black);
    const QRect canvas = compute16x9Canvas(targetRect);
    if (!canvas.isValid()) {
        return;
    }

    const QImage frame1 = VideoDecoder::getCurrentFrame(0);
    const QImage frame2 = VideoDecoder::getCurrentFrame(1);

    const double xf = m_pCrossfader ? qBound(-1.0, m_pCrossfader->get(), 1.0) : 0.0;
    const double mix = (xf + 1.0) * 0.5; // 0.0 = Deck 1, 1.0 = Deck 2

    if (!frame1.isNull() || !frame2.isNull()) {
        switch (m_transition) {
            case TransitionMode::Mix:
                drawCentered(painter, canvas, frame1, 1.0 - mix);
                drawCentered(painter, canvas, frame2, mix);
                break;

            case TransitionMode::Cut:
                drawCentered(painter, canvas, (mix < 0.5) ? frame1 : frame2, 1.0);
                break;

            case TransitionMode::WipeHorizontal: {
                drawCentered(painter, canvas, frame1, 1.0);
                if (!frame2.isNull() && mix > 0.0) {
                    int wipeW = static_cast<int>(canvas.width() * mix);
                    painter.save();
                    painter.setClipRect(canvas.left(), canvas.top(), wipeW, canvas.height());
                    drawCentered(painter, canvas, frame2, 1.0);
                    painter.restore();
                }
                break;
            }

            case TransitionMode::WipeVertical: {
                drawCentered(painter, canvas, frame1, 1.0);
                if (!frame2.isNull() && mix > 0.0) {
                    int wipeH = static_cast<int>(canvas.height() * mix);
                    painter.save();
                    painter.setClipRect(canvas.left(), canvas.top(), canvas.width(), wipeH);
                    drawCentered(painter, canvas, frame2, 1.0);
                    painter.restore();
                }
                break;
            }

            case TransitionMode::Zoom: {
                drawCentered(painter, canvas, frame1, 1.0 - mix);
                if (!frame2.isNull() && mix > 0.01) {
                    double scale = 0.5 + (0.5 * mix);
                    int zw = static_cast<int>(canvas.width() * scale);
                    int zh = static_cast<int>(canvas.height() * scale);
                    QRect zRect(canvas.center().x() - zw / 2, canvas.center().y() - zh / 2, zw, zh);
                    drawCentered(painter, zRect, frame2, mix);
                }
                break;
            }

            case TransitionMode::LumaFade: {
                if (mix < 0.5) {
                    drawCentered(painter, canvas, frame1, 1.0 - (mix * 2.0));
                } else {
                    drawCentered(painter, canvas, frame2, (mix - 0.5) * 2.0);
                }
                break;
            }

            case TransitionMode::SlidePush: {
                int offset = static_cast<int>(canvas.width() * mix);
                drawCentered(painter, canvas.translated(-offset, 0), frame1, 1.0);
                drawCentered(painter, canvas.translated(canvas.width() - offset, 0), frame2, 1.0);
                break;
            }

            case TransitionMode::RgbGlitch: {
                drawCentered(painter, canvas, frame1, 1.0 - mix);
                int jitter = static_cast<int>(std::sin(mix * 31.4159) * 18.0 * (1.0 - std::abs(xf)));
                drawCentered(painter, canvas.translated(jitter, 0), frame2, mix);
                break;
            }
        }
    }

    if (m_cameraSource > 0) {
        renderCameraLayer(painter, canvas);
    }
    if (m_overlayEnabled) {
        renderOverlayLayer(painter, canvas);
    }
    if (m_lowerThirdEnabled) {
        renderLowerThirdLayer(painter, canvas);
    }
    if (m_rgbSplashEnabled) {
        renderRgbSplashLayer(painter, canvas);
    }

    drawOtaSocialOverlays(painter, canvas);

    if (m_isRecording && !isProjectorOutput) {
        renderRecBadge(painter, canvas);
    }
}

// ============================================================================
// Visual Overlay & Camera Layer Painters
// ============================================================================
void MasterVideoWidget::renderCameraLayer(QPainter& painter, const QRect& targetRect) {
    if (m_latestCameraFrame.isNull()) {
        return;
    }
    if (!m_cameraPipMode) {
        m_lastCameraPipRect = QRect();
        drawCentered(painter, targetRect, m_latestCameraFrame, 1.0);
        return;
    }

    const int pipW = qMax(120, static_cast<int>(targetRect.width() * 0.28));
    const int pipH = static_cast<int>(pipW * 9.0 / 16.0);
    const int px = targetRect.left() + static_cast<int>(m_cameraPipPos.x() * targetRect.width());
    const int py = targetRect.top() + static_cast<int>(m_cameraPipPos.y() * targetRect.height());
    m_lastCameraPipRect = QRect(px, py, pipW, pipH);

    painter.save();
    painter.setPen(QPen(QColor(232, 93, 4), 2));
    painter.drawRect(m_lastCameraPipRect);
    drawCentered(painter, m_lastCameraPipRect, m_latestCameraFrame, 1.0);
    painter.restore();
}

void MasterVideoWidget::renderOverlayLayer(QPainter& painter, const QRect& targetRect) {
    if (m_overlayStyle == 1 && !m_overlayPixmap.isNull()) {
        drawCentered(painter, targetRect, m_overlayPixmap.toImage(), 0.9);
        return;
    }

    const double scaleFactor = (targetRect.height() / 720.0) * m_overlayScale;
    QFont font(m_overlayFontFamily, qMax(12, static_cast<int>(28 * scaleFactor)), QFont::Bold);
    QFontMetrics fm(font);
    const int textW = fm.horizontalAdvance(m_overlayText) + 24;
    const int textH = fm.height() + 12;
    const int ox = targetRect.left() + static_cast<int>(m_overlayTextPos.x() * targetRect.width());
    const int oy = targetRect.top() + static_cast<int>(m_overlayTextPos.y() * targetRect.height());
    m_lastOverlayTextRect = QRect(ox, oy, textW, textH);

    painter.save();
    painter.setFont(font);
    painter.setPen(Qt::black);
    painter.drawText(m_lastOverlayTextRect.adjusted(2, 2, 2, 2), Qt::AlignCenter, m_overlayText);
    painter.setPen(m_overlayColor);
    painter.drawText(m_lastOverlayTextRect, Qt::AlignCenter, m_overlayText);
    painter.restore();
}

void MasterVideoWidget::renderLowerThirdLayer(QPainter& painter, const QRect& targetRect) {
    const double scaleFactor = (targetRect.height() / 720.0) * m_lowerThirdScale;
    QFont titleFont(m_lowerThirdFontFamily, qMax(11, static_cast<int>(22 * scaleFactor)), QFont::Bold);
    QFont subFont(m_lowerThirdFontFamily, qMax(9, static_cast<int>(13 * scaleFactor)), QFont::Normal);

    QFontMetrics fmT(titleFont);
    QFontMetrics fmS(subFont);
    const int boxW = qMax(fmT.horizontalAdvance(m_lowerThirdTitle), fmS.horizontalAdvance(m_lowerThirdSubtitle)) + static_cast<int>(44 * scaleFactor);
    const int boxH = fmT.height() + fmS.height() + static_cast<int>(16 * scaleFactor);

    const int lx = targetRect.left() + static_cast<int>(m_lowerThirdPos.x() * targetRect.width());
    const int ly = targetRect.top() + static_cast<int>(m_lowerThirdPos.y() * targetRect.height());
    m_lastLowerThirdRect = QRect(lx, ly, boxW, boxH);

    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setBrush(QColor(16, 16, 24, 215));
    painter.setPen(QPen(m_lowerThirdAccentColor, 2));
    painter.drawRoundedRect(m_lastLowerThirdRect, 6, 6);

    painter.setBrush(m_lowerThirdAccentColor);
    painter.setPen(Qt::NoPen);
    painter.drawRect(lx, ly, static_cast<int>(8 * scaleFactor), boxH);

    painter.setPen(Qt::white);
    painter.setFont(titleFont);
    painter.drawText(lx + static_cast<int>(18 * scaleFactor), ly + fmT.ascent() + static_cast<int>(6 * scaleFactor), m_lowerThirdTitle);

    painter.setPen(QColor(215, 220, 230));
    painter.setFont(subFont);
    painter.drawText(lx + static_cast<int>(18 * scaleFactor), ly + fmT.height() + fmS.ascent() + static_cast<int>(8 * scaleFactor), m_lowerThirdSubtitle);
    painter.restore();
}

void MasterVideoWidget::renderRgbSplashLayer(QPainter& painter, const QRect& targetRect) {
    const double scaleFactor = (targetRect.height() / 720.0) * m_rgbSplashScale;
    QFont font(m_rgbSplashFontFamily, qMax(12, static_cast<int>(24 * scaleFactor)), QFont::Bold);
    QColor rgbColor = QColor::fromHsv(m_rgbPhase, 235, 255);

    painter.save();
    painter.setFont(font);
    QRect bannerRect(targetRect.left(), targetRect.top() + static_cast<int>(targetRect.height() * 0.44),
            targetRect.width(), static_cast<int>(48 * scaleFactor));
    painter.fillRect(bannerRect, QColor(0, 0, 0, 150));
    painter.setPen(rgbColor);
    painter.drawText(bannerRect, Qt::AlignCenter, m_rgbSplashText);
    painter.restore();
}

void MasterVideoWidget::renderRecBadge(QPainter& painter, const QRect& targetRect) {
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    QRect badge(targetRect.right() - 78, targetRect.top() + 14, 64, 24);
    painter.setBrush(QColor(200, 20, 20, 220));
    painter.setPen(Qt::NoPen);
    painter.drawRoundedRect(badge, 4, 4);
    painter.setPen(Qt::white);
    painter.setFont(QFont(QStringLiteral("Arial"), 10, QFont::Bold));
    painter.drawText(badge, Qt::AlignCenter, QStringLiteral("● REC"));
    painter.restore();
}

// ============================================================================
// OTA Social Profiles, Helpers & Persistence
// ============================================================================
void MasterVideoWidget::initDefaultSocialProfiles() {
    if (!m_otaOverlay.profiles.isEmpty()) {
        return;
    }
    m_otaOverlay.profiles = {
            {QStringLiteral("instagram"), QStringLiteral("Instagram"), QStringLiteral("@nightwolvesent"), QStringLiteral("FOLLOW FOR LIVE SETS"), QColor(225, 48, 108)},
            {QStringLiteral("tiktok"), QStringLiteral("TikTok"), QStringLiteral("@nightwolvesent"), QStringLiteral("TAG US IN YOUR CLIPS"), QColor(0, 242, 234)},
            {QStringLiteral("youtube"), QStringLiteral("YouTube"), QStringLiteral("Night Wolves Ent"), QStringLiteral("SUBSCRIBE FOR FULL MIXES"), QColor(255, 0, 0)},
            {QStringLiteral("soundcloud"), QStringLiteral("SoundCloud"), QStringLiteral("nightwolvesent"), QStringLiteral("STREAM LATEST REMIXES"), QColor(255, 85, 0)},
            {QStringLiteral("twitch"), QStringLiteral("Twitch"), QStringLiteral("nightwolvesent"), QStringLiteral("LIVE VJ STREAM"), QColor(145, 70, 255)},
            {QStringLiteral("x"), QStringLiteral("X"), QStringLiteral("@nightwolvesent"), QStringLiteral("UPCOMING GIG UPDATES"), QColor(230, 230, 235)}
    };
}

QColor MasterVideoWidget::generateRandomVibrantColor() const {
    int hue = QRandomGenerator::global()->bounded(360);
    return QColor::fromHsv(hue, 230, 255);
}

QString MasterVideoWidget::formatSocialHandle(const QString& platformId, const QString& raw) const {
    QString trimmed = raw.trimmed();
    if (trimmed.isEmpty()) {
        return trimmed;
    }
    if ((platformId == QStringLiteral("instagram") || platformId == QStringLiteral("tiktok") || platformId == QStringLiteral("x")) &&
            !trimmed.startsWith(QLatin1Char('@'))) {
        return QLatin1Char('@') + trimmed;
    }
    return trimmed;
}

void MasterVideoWidget::triggerSocialOverlay(int profileIndex) {
    initDefaultSocialProfiles();
    if (m_otaOverlay.profiles.isEmpty()) {
        return;
    }
    m_otaOverlay.activeSocialIndex = qBound(0, profileIndex, m_otaOverlay.profiles.size() - 1);
    m_otaOverlay.socialVisible = true;
    m_otaOverlay.triggerMs = QDateTime::currentMSecsSinceEpoch();

    if (m_otaOverlay.animMode == OverlayAnim::RandomEachTrigger) {
        m_otaOverlay.latchedAnim = static_cast<OverlayAnim>(QRandomGenerator::global()->bounded(4));
    } else {
        m_otaOverlay.latchedAnim = m_otaOverlay.animMode;
    }
    if (m_otaOverlay.randomColorMode) {
        m_otaOverlay.latchedColor = generateRandomVibrantColor();
    }
    syncToolbarStates();
    update();
}

void MasterVideoWidget::onPromoLoopTimeout() {
    if (!m_otaOverlay.promoLoopActive || m_otaOverlay.profiles.isEmpty()) {
        return;
    }
    if (m_otaOverlay.socialVisible) {
        m_otaOverlay.socialVisible = false;
        update();
        return;
    }
    int nextIdx = (m_otaOverlay.activeSocialIndex + 1) % m_otaOverlay.profiles.size();
    triggerSocialOverlay(nextIdx);
}
void MasterVideoWidget::loadOverlaySettings() {
    initDefaultSocialProfiles();
    QSettings settings(QStringLiteral("PhoenixVJ"), QStringLiteral("OverlayManager"));

    m_lowerThirdTitle = settings.value(QStringLiteral("lowerThird/title"), m_lowerThirdTitle).toString();
    m_lowerThirdSubtitle = settings.value(QStringLiteral("lowerThird/subtitle"), m_lowerThirdSubtitle).toString();
    m_lowerThirdPos = settings.value(QStringLiteral("lowerThird/pos"), m_lowerThirdPos).toPointF();
    m_lowerThirdScale = settings.value(QStringLiteral("lowerThird/scale"), m_lowerThirdScale).toDouble();

    m_otaOverlay.fontFamily = settings.value(QStringLiteral("ota/fontFamily"), m_otaOverlay.fontFamily).toString();
    m_otaOverlay.fontSize = settings.value(QStringLiteral("ota/fontSize"), m_otaOverlay.fontSize).toInt();
    m_otaOverlay.socialNormPos = settings.value(QStringLiteral("ota/socialPos"), m_otaOverlay.socialNormPos).toPointF();
    m_otaOverlay.socialScale = settings.value(QStringLiteral("ota/socialScale"), m_otaOverlay.socialScale).toFloat();
    m_otaOverlay.animMode = static_cast<OverlayAnim>(
            settings.value(QStringLiteral("ota/animMode"), static_cast<int>(m_otaOverlay.animMode)).toInt());
    m_otaOverlay.randomColorMode = settings.value(QStringLiteral("ota/randomColor"), m_otaOverlay.randomColorMode).toBool();

    m_otaOverlay.logoVisible = settings.value(QStringLiteral("ota/logoVisible"), false).toBool();
    m_otaOverlay.logoPath = settings.value(QStringLiteral("ota/logoPath"), QString()).toString();
    m_otaOverlay.logoNormPos = settings.value(QStringLiteral("ota/logoPos"), m_otaOverlay.logoNormPos).toPointF();
    m_otaOverlay.logoScale = settings.value(QStringLiteral("ota/logoScale"), m_otaOverlay.logoScale).toFloat();
    if (!m_otaOverlay.logoPath.isEmpty()) {
        m_otaOverlay.logoImage.load(m_otaOverlay.logoPath);
    }

    for (int i = 0; i < m_otaOverlay.profiles.size(); ++i) {
        const QString prefix = QStringLiteral("ota/profile_%1/").arg(i);
        m_otaOverlay.profiles[i].handle = settings.value(prefix + QStringLiteral("handle"), m_otaOverlay.profiles[i].handle).toString();
        m_otaOverlay.profiles[i].subtitle = settings.value(prefix + QStringLiteral("subtitle"), m_otaOverlay.profiles[i].subtitle).toString();
    }
}

void MasterVideoWidget::saveOverlaySettings() {
    QSettings settings(QStringLiteral("PhoenixVJ"), QStringLiteral("OverlayManager"));

    settings.setValue(QStringLiteral("lowerThird/title"), m_lowerThirdTitle);
    settings.setValue(QStringLiteral("lowerThird/subtitle"), m_lowerThirdSubtitle);
    settings.setValue(QStringLiteral("lowerThird/pos"), m_lowerThirdPos);
    settings.setValue(QStringLiteral("lowerThird/scale"), m_lowerThirdScale);

    settings.setValue(QStringLiteral("ota/fontFamily"), m_otaOverlay.fontFamily);
    settings.setValue(QStringLiteral("ota/fontSize"), m_otaOverlay.fontSize);
    settings.setValue(QStringLiteral("ota/socialPos"), m_otaOverlay.socialNormPos);
    settings.setValue(QStringLiteral("ota/socialScale"), m_otaOverlay.socialScale);
    settings.setValue(QStringLiteral("ota/animMode"), static_cast<int>(m_otaOverlay.animMode));
    settings.setValue(QStringLiteral("ota/randomColor"), m_otaOverlay.randomColorMode);

    settings.setValue(QStringLiteral("ota/logoVisible"), m_otaOverlay.logoVisible);
    settings.setValue(QStringLiteral("ota/logoPath"), m_otaOverlay.logoPath);
    settings.setValue(QStringLiteral("ota/logoPos"), m_otaOverlay.logoNormPos);
    settings.setValue(QStringLiteral("ota/logoScale"), m_otaOverlay.logoScale);

    for (int i = 0; i < m_otaOverlay.profiles.size(); ++i) {
        const QString prefix = QStringLiteral("ota/profile_%1/").arg(i);
        settings.setValue(prefix + QStringLiteral("handle"), m_otaOverlay.profiles[i].handle);
        settings.setValue(prefix + QStringLiteral("subtitle"), m_otaOverlay.profiles[i].subtitle);
    }
}

void MasterVideoWidget::drawOtaSocialOverlays(QPainter& painter, const QRect& targetRect) {
    if (!targetRect.isValid()) {
        return;
    }

    if (m_otaOverlay.logoVisible && !m_otaOverlay.logoImage.isNull()) {
        const int baseW = qMax(48, static_cast<int>(targetRect.width() * 0.14 * m_otaOverlay.logoScale));
        QImage scaledLogo = m_otaOverlay.logoImage.scaledToWidth(baseW, Qt::SmoothTransformation);
        const int lx = targetRect.left() + static_cast<int>(m_otaOverlay.logoNormPos.x() * targetRect.width());
        const int ly = targetRect.top() + static_cast<int>(m_otaOverlay.logoNormPos.y() * targetRect.height());
        m_lastOtaLogoRect = QRect(lx, ly, scaledLogo.width(), scaledLogo.height());
        painter.drawImage(m_lastOtaLogoRect.topLeft(), scaledLogo);
    } else {
        m_lastOtaLogoRect = QRect();
    }

    if (!m_otaOverlay.socialVisible || m_otaOverlay.profiles.isEmpty()) {
        m_lastOtaSocialRect = QRect();
        return;
    }

    const int idx = qBound(0, m_otaOverlay.activeSocialIndex, m_otaOverlay.profiles.size() - 1);
    const SocialProfile& prof = m_otaOverlay.profiles[idx];

    const qint64 elapsed = QDateTime::currentMSecsSinceEpoch() - m_otaOverlay.triggerMs;
    const double t = qBound(0.0, elapsed / 350.0, 1.0);
    const double ease = 1.0 - std::pow(1.0 - t, 3.0);

    QColor accent = m_otaOverlay.randomColorMode ? m_otaOverlay.latchedColor : prof.brandColor;
    if (m_otaOverlay.latchedAnim == OverlayAnim::RgbPulse) {
        int hue = static_cast<int>((elapsed / 8) % 360);
        accent = QColor::fromHsv(hue, 230, 255);
    }

    const double scaleFactor = (targetRect.height() / 720.0) * m_otaOverlay.socialScale;
    QFont titleFont(m_otaOverlay.fontFamily, qMax(10, static_cast<int>(m_otaOverlay.fontSize * scaleFactor)), QFont::Bold);
    QFont subFont(m_otaOverlay.fontFamily, qMax(8, static_cast<int>(m_otaOverlay.fontSize * 0.55 * scaleFactor)), QFont::Normal);

    QFontMetrics fmTitle(titleFont);
    QFontMetrics fmSub(subFont);
    const QString handleText = formatSocialHandle(prof.platformId, prof.handle);
    const int textW = qMax(fmTitle.horizontalAdvance(handleText), fmSub.horizontalAdvance(prof.subtitle));
    const int badgeW = qMax(28, static_cast<int>(36 * scaleFactor));
    const int boxW = badgeW + textW + static_cast<int>(36 * scaleFactor);
    const int boxH = fmTitle.height() + fmSub.height() + static_cast<int>(16 * scaleFactor);

    int bx = targetRect.left() + static_cast<int>(m_otaOverlay.socialNormPos.x() * targetRect.width());
    int by = targetRect.top() + static_cast<int>(m_otaOverlay.socialNormPos.y() * targetRect.height());

    painter.save();
    if (m_otaOverlay.latchedAnim == OverlayAnim::SlideLeft) {
        bx -= static_cast<int>((1.0 - ease) * (boxW + 40));
    } else if (m_otaOverlay.latchedAnim == OverlayAnim::SlideUp) {
        by += static_cast<int>((1.0 - ease) * 60);
    } else if (m_otaOverlay.latchedAnim == OverlayAnim::Fade) {
        painter.setOpacity(ease);
    }

    m_lastOtaSocialRect = QRect(bx, by, boxW, boxH);

    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setBrush(QColor(14, 14, 20, 220));
    painter.setPen(QPen(accent, 2));
    painter.drawRoundedRect(m_lastOtaSocialRect, 8, 8);

    QRect stripeRect(bx, by, badgeW, boxH);
    painter.setBrush(accent);
    painter.setPen(Qt::NoPen);
    painter.drawRoundedRect(stripeRect, 6, 6);

    painter.setPen(Qt::white);
    painter.setFont(titleFont);
    const int textX = bx + badgeW + static_cast<int>(12 * scaleFactor);
    painter.drawText(textX, by + fmTitle.ascent() + static_cast<int>(6 * scaleFactor), handleText);

    painter.setPen(QColor(210, 215, 225));
    painter.setFont(subFont);
    painter.drawText(textX, by + fmTitle.height() + fmSub.ascent() + static_cast<int>(8 * scaleFactor), prof.subtitle);
    painter.restore();
}
void MasterVideoWidget::openOverlayManagerDialog() {
    initDefaultSocialProfiles();

    QDialog dlg(this);
    dlg.setWindowTitle(QStringLiteral("PhoenixVJ — OTA Social & Watermark Manager"));
    dlg.setMinimumWidth(440);
    dlg.setStyleSheet(QStringLiteral(
            "QDialog { background-color: #16161D; color: #EAEAEF; }"
            "QLabel { color: #EAEAEF; font-size: 12px; }"
            "QLineEdit, QComboBox, QDoubleSpinBox { background-color: #22222C; color: #FFFFFF; "
            "border: 1px solid #3C3C4A; border-radius: 4px; padding: 4px; }"
            "QPushButton { background-color: #E85D04; color: #FFFFFF; border-radius: 4px; padding: 6px 12px; font-weight: bold; }"));

    QVBoxLayout* mainLayout = new QVBoxLayout(&dlg);
    QFormLayout* form = new QFormLayout();

    QComboBox* profileCombo = new QComboBox(&dlg);
    for (const auto& p : m_otaOverlay.profiles) {
        profileCombo->addItem(p.displayName);
    }
    profileCombo->setCurrentIndex(qBound(0, m_otaOverlay.activeSocialIndex, m_otaOverlay.profiles.size() - 1));

    QLineEdit* handleEdit = new QLineEdit(m_otaOverlay.profiles[profileCombo->currentIndex()].handle, &dlg);
    QLineEdit* subtitleEdit = new QLineEdit(m_otaOverlay.profiles[profileCombo->currentIndex()].subtitle, &dlg);

    connect(profileCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [&](int idx) {
        if (idx >= 0 && idx < m_otaOverlay.profiles.size()) {
            handleEdit->setText(m_otaOverlay.profiles[idx].handle);
            subtitleEdit->setText(m_otaOverlay.profiles[idx].subtitle);
        }
    });

    QComboBox* animCombo = new QComboBox(&dlg);
    animCombo->addItems({QStringLiteral("Slide Left"), QStringLiteral("Slide Up"), QStringLiteral("Fade"),
            QStringLiteral("RGB Pulse"), QStringLiteral("Random Each Trigger")});
    animCombo->setCurrentIndex(static_cast<int>(m_otaOverlay.animMode));

    QCheckBox* promoLoopCheck = new QCheckBox(QStringLiteral("Auto-cycle social banners every 12s"), &dlg);
    promoLoopCheck->setChecked(m_otaOverlay.promoLoopActive);

    QCheckBox* logoVisCheck = new QCheckBox(QStringLiteral("Show Corner Logo / Watermark"), &dlg);
    logoVisCheck->setChecked(m_otaOverlay.logoVisible);

    QPushButton* browseLogoBtn = new QPushButton(QStringLiteral("Select Logo PNG..."), &dlg);
    QString selectedLogoPath = m_otaOverlay.logoPath;
    connect(browseLogoBtn, &QPushButton::clicked, &dlg, [&]() {
        QString file = QFileDialog::getOpenFileName(&dlg, QStringLiteral("Choose Watermark Logo"), QString(),
                QStringLiteral("Images (*.png *.jpg *.jpeg *.webp)"));
        if (!file.isEmpty()) {
            selectedLogoPath = file;
        }
    });

    QDoubleSpinBox* logoScaleSpin = new QDoubleSpinBox(&dlg);
    logoScaleSpin->setRange(0.2, 3.0);
    logoScaleSpin->setSingleStep(0.1);
    logoScaleSpin->setValue(m_otaOverlay.logoScale);

    form->addRow(QStringLiteral("Platform:"), profileCombo);
    form->addRow(QStringLiteral("Handle:"), handleEdit);
    form->addRow(QStringLiteral("Subtitle:"), subtitleEdit);
    form->addRow(QStringLiteral("Animation:"), animCombo);
    form->addRow(QString(), promoLoopCheck);
    form->addRow(QString(), logoVisCheck);
    form->addRow(QStringLiteral("Watermark:"), browseLogoBtn);
    form->addRow(QStringLiteral("Logo Scale:"), logoScaleSpin);
    mainLayout->addLayout(form);

    QHBoxLayout* btnRow = new QHBoxLayout();
    QPushButton* triggerNowBtn = new QPushButton(QStringLiteral("Trigger Banner Now"), &dlg);
    QPushButton* saveCloseBtn = new QPushButton(QStringLiteral("Save & Close"), &dlg);
    btnRow->addWidget(triggerNowBtn);
    btnRow->addStretch(1);
    btnRow->addWidget(saveCloseBtn);
    mainLayout->addLayout(btnRow);

    auto applyChanges = [&]() {
        int idx = profileCombo->currentIndex();
        if (idx >= 0 && idx < m_otaOverlay.profiles.size()) {
            m_otaOverlay.profiles[idx].handle = handleEdit->text().trimmed();
            m_otaOverlay.profiles[idx].subtitle = subtitleEdit->text().trimmed();
            m_otaOverlay.activeSocialIndex = idx;
        }
        m_otaOverlay.animMode = static_cast<OverlayAnim>(animCombo->currentIndex());
        m_otaOverlay.promoLoopActive = promoLoopCheck->isChecked();
        if (m_pPromoLoopTimer) {
            if (m_otaOverlay.promoLoopActive) {
                m_pPromoLoopTimer->start(12000);
            } else {
                m_pPromoLoopTimer->stop();
            }
        }
        m_otaOverlay.logoVisible = logoVisCheck->isChecked();
        m_otaOverlay.logoScale = static_cast<float>(logoScaleSpin->value());
        if (!selectedLogoPath.isEmpty() && selectedLogoPath != m_otaOverlay.logoPath) {
            m_otaOverlay.logoPath = selectedLogoPath;
            m_otaOverlay.logoImage.load(m_otaOverlay.logoPath);
        }
        saveOverlaySettings();
        update();
    };

    connect(triggerNowBtn, &QPushButton::clicked, &dlg, [&]() {
        applyChanges();
        triggerSocialOverlay(profileCombo->currentIndex());
    });

    connect(saveCloseBtn, &QPushButton::clicked, &dlg, [&]() {
        applyChanges();
        dlg.accept();
    });

    dlg.exec();
}

// ============================================================================
// Text Editors & Pre-Rec Setup Dialog
// ============================================================================
void MasterVideoWidget::editSplashText() {
    bool ok = false;
    QString text = QInputDialog::getText(this, QStringLiteral("RGB Splash Banner"),
            QStringLiteral("Splash Text:"), QLineEdit::Normal, m_rgbSplashText, &ok);
    if (ok && !text.trimmed().isEmpty()) {
        m_rgbSplashText = text.trimmed();
        update();
    }
}

void MasterVideoWidget::editLowerThirdText() {
    bool okTitle = false;
    QString title = QInputDialog::getText(this, QStringLiteral("Lower-Third Title"),
            QStringLiteral("Main Title:"), QLineEdit::Normal, m_lowerThirdTitle, &okTitle);
    if (!okTitle) {
        return;
    }
    bool okSub = false;
    QString sub = QInputDialog::getText(this, QStringLiteral("Lower-Third Subtitle"),
            QStringLiteral("Subtitle:"), QLineEdit::Normal, m_lowerThirdSubtitle, &okSub);
    if (okSub) {
        m_lowerThirdTitle = title.trimmed();
        m_lowerThirdSubtitle = sub.trimmed();
        saveOverlaySettings();
        update();
    }
}

bool MasterVideoWidget::showPreRecSetupDialog() {
    if (m_recSaveDir.isEmpty()) {
        m_recSaveDir = QStandardPaths::writableLocation(QStandardPaths::MoviesLocation);
    }
    if (m_recFileName.isEmpty()) {
        m_recFileName = QStringLiteral("PhoenixVJ_%1.mp4")
                                .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmmss")));
    }

    QDialog dlg(this);
    dlg.setWindowTitle(QStringLiteral("PhoenixVJ — Video Recording Setup"));
    QFormLayout* form = new QFormLayout(&dlg);

    QLineEdit* fileEdit = new QLineEdit(m_recFileName, &dlg);
    QComboBox* resCombo = new QComboBox(&dlg);
    resCombo->addItems({QStringLiteral("1280x720 (720p HD)"), QStringLiteral("1920x1080 (1080p Full HD)")});
    resCombo->setCurrentIndex(m_recWidth == 1920 ? 1 : 0);

    form->addRow(QStringLiteral("File Name:"), fileEdit);
    form->addRow(QStringLiteral("Resolution:"), resCombo);

    QHBoxLayout* row = new QHBoxLayout();
    QPushButton* okBtn = new QPushButton(QStringLiteral("Start Recording"), &dlg);
    QPushButton* cancelBtn = new QPushButton(QStringLiteral("Cancel"), &dlg);
    row->addWidget(okBtn);
    row->addWidget(cancelBtn);
    form->addRow(row);

    connect(okBtn, &QPushButton::clicked, &dlg, &QDialog::accept);
    connect(cancelBtn, &QPushButton::clicked, &dlg, &QDialog::reject);

    if (dlg.exec() != QDialog::Accepted) {
        return false;
    }

    m_recFileName = fileEdit->text().trimmed();
    if (resCombo->currentIndex() == 1) {
        m_recWidth = 1920;
        m_recHeight = 1080;
    } else {
        m_recWidth = 1280;
        m_recHeight = 720;
    }
    m_recordingOutputPath = QDir(m_recSaveDir).filePath(m_recFileName);
    return true;
}

// ============================================================================
// Qt Widget Events (Paint, Resize, Context Menu & Dragging)
// ============================================================================
void MasterVideoWidget::enterEvent(QEvent* event) {
    QWidget::enterEvent(event);
    if (m_pLeftToolbar) {
        m_pLeftToolbar->show();
    }
    if (m_pRightToolbar) {
        m_pRightToolbar->show();
    }
}

void MasterVideoWidget::leaveEvent(QEvent* event) {
    QWidget::leaveEvent(event);
    if (!m_toolbarPinned) {
        if (m_pLeftToolbar) {
            m_pLeftToolbar->hide();
        }
        if (m_pRightToolbar) {
            m_pRightToolbar->hide();
        }
    }
}

void MasterVideoWidget::paintEvent(QPaintEvent* event) {
    Q_UNUSED(event);
    QPainter painter(this);
    renderComposite(painter, rect(), false);
}

void MasterVideoWidget::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    updateToolbarGeometry();
}

void MasterVideoWidget::mouseDoubleClickEvent(QMouseEvent* event) {
    Q_UNUSED(event);
    toggleProjectorWindow();
}

void MasterVideoWidget::contextMenuEvent(QContextMenuEvent* event) {
    QMenu menu(this);
    menu.setStyleSheet(QStringLiteral(
            "QMenu { background-color: #16161D; color: #EAEAEF; border: 1px solid #3C3C48; font-size: 11px; }"
            "QMenu::item { padding: 5px 14px; }"
            "QMenu::item:selected { background-color: #E85D04; color: #FFFFFF; }"));

    QAction* projAct = menu.addAction(QStringLiteral("Toggle Projector Output Window"));
    connect(projAct, &QAction::triggered, this, &MasterVideoWidget::toggleProjectorWindow);

    QAction* pinAct = menu.addAction(QStringLiteral("Pin Side Toolbars"));
    pinAct->setCheckable(true);
    pinAct->setChecked(m_toolbarPinned);
    connect(pinAct, &QAction::triggered, this, [this](bool checked) {
        m_toolbarPinned = checked;
        updateToolbarGeometry();
    });

    menu.addSeparator();
    QAction* otaAct = menu.addAction(QStringLiteral("OTA Social & Watermark Manager..."));
    connect(otaAct, &QAction::triggered, this, &MasterVideoWidget::openOverlayManagerDialog);

    QAction* l3rdAct = menu.addAction(QStringLiteral("Edit Lower-Third Text..."));
    connect(l3rdAct, &QAction::triggered, this, &MasterVideoWidget::editLowerThirdText);

    QAction* splashAct = menu.addAction(QStringLiteral("Edit RGB Splash Text..."));
    connect(splashAct, &QAction::triggered, this, &MasterVideoWidget::editSplashText);

    menu.exec(event->globalPos());
}

void MasterVideoWidget::mousePressEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton) {
        if (m_otaOverlay.socialVisible && m_lastOtaSocialRect.contains(event->pos())) {
            m_dragTarget = DragTarget::OtaSocial;
            m_dragOffset = QPointF(event->pos() - m_lastOtaSocialRect.topLeft());
            setCursor(Qt::ClosedHandCursor);
            return;
        }
        if (m_otaOverlay.logoVisible && m_lastOtaLogoRect.contains(event->pos())) {
            m_dragTarget = DragTarget::OtaLogo;
            m_dragOffset = QPointF(event->pos() - m_lastOtaLogoRect.topLeft());
            setCursor(Qt::ClosedHandCursor);
            return;
        }
        if (m_lowerThirdEnabled && m_lastLowerThirdRect.contains(event->pos())) {
            m_dragTarget = DragTarget::LowerThird;
            m_dragOffset = QPointF(event->pos() - m_lastLowerThirdRect.topLeft());
            setCursor(Qt::ClosedHandCursor);
            return;
        }
        if (m_overlayEnabled && m_overlayStyle == 2 && m_lastOverlayTextRect.contains(event->pos())) {
            m_dragTarget = DragTarget::OverlayText;
            m_dragOffset = QPointF(event->pos() - m_lastOverlayTextRect.topLeft());
            setCursor(Qt::ClosedHandCursor);
            return;
        }
        if (m_cameraSource > 0 && m_cameraPipMode && m_lastCameraPipRect.contains(event->pos())) {
            m_dragTarget = DragTarget::CameraPip;
            m_dragOffset = QPointF(event->pos() - m_lastCameraPipRect.topLeft());
            setCursor(Qt::ClosedHandCursor);
            return;
        }
    }
    QWidget::mousePressEvent(event);
}

void MasterVideoWidget::mouseMoveEvent(QMouseEvent* event) {
    if (m_dragTarget != DragTarget::None) {
        const QRect canvas = compute16x9Canvas(rect());
        if (canvas.width() > 0 && canvas.height() > 0) {
            QPointF newTopLeft = QPointF(event->pos()) - m_dragOffset;
            double normX = qBound(0.0, (newTopLeft.x() - canvas.left()) / canvas.width(), 0.92);
            double normY = qBound(0.0, (newTopLeft.y() - canvas.top()) / canvas.height(), 0.92);

            if (m_dragTarget == DragTarget::OtaSocial)        m_otaOverlay.socialNormPos = QPointF(normX, normY);
            else if (m_dragTarget == DragTarget::OtaLogo)     m_otaOverlay.logoNormPos = QPointF(normX, normY);
            else if (m_dragTarget == DragTarget::LowerThird)  m_lowerThirdPos = QPointF(normX, normY);
            else if (m_dragTarget == DragTarget::OverlayText) m_overlayTextPos = QPointF(normX, normY);
            else if (m_dragTarget == DragTarget::CameraPip)   m_cameraPipPos = QPointF(normX, normY);

            update();
            return;
        }
    }
    QWidget::mouseMoveEvent(event);
}

void MasterVideoWidget::mouseReleaseEvent(QMouseEvent* event) {
    if (m_dragTarget != DragTarget::None) {
        if (m_dragTarget == DragTarget::OtaSocial ||
            m_dragTarget == DragTarget::OtaLogo ||
            m_dragTarget == DragTarget::LowerThird) {
            saveOverlaySettings();
        }
        m_dragTarget = DragTarget::None;
        setCursor(Qt::ArrowCursor);
    }
    QWidget::mouseReleaseEvent(event);
}
