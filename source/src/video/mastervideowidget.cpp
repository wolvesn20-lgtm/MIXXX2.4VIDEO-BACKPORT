#include "video/mastervideowidget.h"
#include "video/videowidget.h"

#include <QAction>
#include <QCloseEvent>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLinearGradient>
#include <QMenu>
#include <QRandomGenerator>
#include <QTimer>
#include <QVBoxLayout>
#include <QtGlobal>
#include <QtMath>
#include <QScreen>
#include <QMouseEvent>
#include <QLineEdit>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QColorDialog>
#include <QFontDialog>

namespace {
class RightClickMenuFilter : public QObject {
  public:
    RightClickMenuFilter(QWidget* target, std::function<void(QMenu&)> builder)
            : QObject(target), m_target(target), m_builder(std::move(builder)) {}

  protected:
    bool eventFilter(QObject* obj, QEvent* event) override {
        if (obj == m_target) {
            if (event->type() == QEvent::MouseButtonPress) {
                auto* me = static_cast<QMouseEvent*>(event);
                if (me->button() == Qt::RightButton) {
                    QMenu menu(m_target);
                    m_builder(menu);
                    menu.exec(me->globalPos());
                    return true;
                }
            } else if (event->type() == QEvent::ContextMenu) {
                event->accept();
                return true;
            }
        }
        return QObject::eventFilter(obj, event);
    }

  private:
    QWidget* m_target;
    std::function<void(QMenu&)> m_builder;
};
} // namespace

ProjectorWindow::ProjectorWindow(MasterVideoWidget* pMaster, QWidget* parent)
        : QWidget(parent, Qt::Window),
          m_pMaster(pMaster) {
    setWindowTitle(QStringLiteral("Phoenix Master Video Output"));
    setAttribute(Qt::WA_OpaquePaintEvent);
    resize(1280, 720);
}

void ProjectorWindow::paintEvent(QPaintEvent* event) {
    Q_UNUSED(event);
    QPainter painter(this);
    if (m_pMaster) {
        m_pMaster->renderComposite(painter, rect(), true);
    } else {
        painter.fillRect(rect(), Qt::black);
    }
}

void ProjectorWindow::mouseDoubleClickEvent(QMouseEvent* event) {
    Q_UNUSED(event);
    if (!m_isCustomFullScreen) {
        m_savedGeometry = geometry();
        m_isCustomFullScreen = true;

        QScreen* pScreen = windowHandle() ? windowHandle()->screen() : QGuiApplication::primaryScreen();
        QRect screenGeom = pScreen ? pScreen->geometry() : QRect(0, 0, 1280, 720);

        setWindowFlags(Qt::Window | Qt::FramelessWindowHint);
        setGeometry(screenGeom);
        show();
        raise();
        activateWindow();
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

MasterVideoWidget::MasterVideoWidget(QWidget* parent)
        : QWidget(parent) {
    setAttribute(Qt::WA_OpaquePaintEvent);
    setToolTip(QStringLiteral("Double-click: Pop out Phoenix Projector | Right-click: Edit Texts & Options"));

    m_pCrossfader = new ControlProxy(ConfigKey("[Master]", "crossfader"), this);
    m_pVol1 = new ControlProxy(ConfigKey("[Channel1]", "volume"), this);
    m_pVol2 = new ControlProxy(ConfigKey("[Channel2]", "volume"), this);
    m_pPlay1 = new ControlProxy(ConfigKey("[Channel1]", "play"), this);
    m_pPlay2 = new ControlProxy(ConfigKey("[Channel2]", "play"), this);
    m_pBeatActive1 = new ControlProxy(ConfigKey("[Channel1]", "beat_active"), this);
    m_pBeatActive2 = new ControlProxy(ConfigKey("[Channel2]", "beat_active"), this);

    m_pTransitionControl = new ControlObject(ConfigKey("[Master]", "video_transition"));
    m_pTransitionControl->set(0.0);

    m_pUpfaderPreviewControl = new ControlObject(ConfigKey("[Master]", "video_upfader_preview"));
    m_pUpfaderPreviewControl->set(1.0);

    m_pCueTransitionControl = new ControlObject(ConfigKey("[Master]", "video_transition_cue"));
    m_pCueTransitionControl->set(0.0);

    m_pAutoPlayControl = new ControlObject(ConfigKey("[Master]", "video_auto_play"));
    m_pAutoPlayControl->set(1.0);

    m_pRandomTransitionControl = new ControlObject(ConfigKey("[Master]", "video_random_transition"));
    m_pRandomTransitionControl->set(0.0);

    m_pBeatSyncControl = new ControlObject(ConfigKey("[Master]", "video_beat_sync"));
    m_pBeatSyncControl->set(0.0);

    m_pCameraSourceControl = new ControlObject(ConfigKey("[Master]", "video_camera_source"));
    m_pCameraSourceControl->set(0.0);

    m_pLowerThirdControl = new ControlObject(ConfigKey("[Master]", "video_lower_third"));
    m_pLowerThirdControl->set(0.0);

    m_pOverlayControl = new ControlObject(ConfigKey("[Master]", "video_overlay"));
    m_pOverlayControl->set(0.0);

    m_pRgbSplashControl = new ControlObject(ConfigKey("[Master]", "video_rgb_splash"));
    m_pRgbSplashControl->set(0.0);

    buildQuickToolbar();

        QTimer* pRefreshTimer = new QTimer(this);
    connect(pRefreshTimer, &QTimer::timeout, this, [this]() {
        m_rgbPhase = (m_rgbPhase + 6) % 360;

        if (m_pTransitionControl) {
            int modeVal = qBound(0, static_cast<int>(m_pTransitionControl->get()), 7);
            m_transition = static_cast<TransitionMode>(modeVal);
        }
        if (m_pUpfaderPreviewControl) {
            bool wantPreview = m_pUpfaderPreviewControl->get() > 0.5;
            if (wantPreview != VideoWidget::isUpfaderPreviewEnabled()) {
                VideoWidget::setUpfaderPreviewEnabled(wantPreview);
            }
        }
        if (m_pCueTransitionControl) {
            m_cueTransition = m_pCueTransitionControl->get() > 0.5;
        }
        if (m_pAutoPlayControl) {
            m_autoPlayEnabled = m_pAutoPlayControl->get() > 0.5;
        }
        if (m_pRandomTransitionControl) {
            m_randomTransition = m_pRandomTransitionControl->get() > 0.5;
        }
        if (m_pBeatSyncControl) {
            m_beatSyncEnabled = m_pBeatSyncControl->get() > 0.5;
        }
        if (m_pCameraSourceControl) {
            m_cameraSource = qBound(0, static_cast<int>(m_pCameraSourceControl->get()), 3);
        }
        if (m_pLowerThirdControl) {
            m_lowerThirdEnabled = m_pLowerThirdControl->get() > 0.5;
        }
        if (m_pOverlayControl) {
            m_overlayEnabled = m_pOverlayControl->get() > 0.5;
        }
        if (m_pRgbSplashControl) {
            m_rgbSplashEnabled = m_pRgbSplashControl->get() > 0.5;
        }
        if (m_beatSyncEnabled && m_randomTransition) {
            bool beatHit = (m_pBeatActive1 && m_pBeatActive1->get() > 0.5) ||
                           (m_pBeatActive2 && m_pBeatActive2->get() > 0.5);
            static bool prevBeat = false;
            if (beatHit && !prevBeat) {
                int nextMode = QRandomGenerator::global()->bounded(8);
                setTransitionMode(static_cast<TransitionMode>(nextMode));
            }
            prevBeat = beatHit;
        }

        if (m_autoFadeActive && m_pCrossfader) {
            m_autoFadeProgress += 0.03;
            if (m_autoFadeProgress >= 1.0) {
                m_autoFadeProgress = 1.0;
                m_autoFadeActive = false;
            }
            double nextXfader = m_autoFadeStart + (m_autoFadeTarget - m_autoFadeStart) * m_autoFadeProgress;
            m_pCrossfader->set(nextXfader);
        }

        syncToolbarStates();
        update();
        if (m_pProjectorWindow && m_pProjectorWindow->isVisible()) {
            m_pProjectorWindow->update();
        }
    });
    pRefreshTimer->start(33);
}

void MasterVideoWidget::setupUniqueButtonContextMenus() {
    auto bindMenu = [](QWidget* w, std::function<void(QMenu&)> builder) {
        if (!w) return;
        auto* filter = new RightClickMenuFilter(w, std::move(builder));
        w->setContextMenuPolicy(Qt::CustomContextMenu);
        w->installEventFilter(filter);
        for (QWidget* child : w->findChildren<QWidget*>()) {
            child->setContextMenuPolicy(Qt::CustomContextMenu);
            child->installEventFilter(filter);
        }
    };

    auto setLowerThirdActive = [this](bool active) {
        m_lowerThirdEnabled = active;
        if (m_pLowerThirdControl) m_pLowerThirdControl->set(active ? 1.0 : 0.0);
        update();
    };

    auto setOverlayActive = [this](bool active) {
        m_overlayEnabled = active;
        if (m_pOverlayControl) m_pOverlayControl->set(active ? 1.0 : 0.0);
        update();
    };

    // 1. LOWER 3RD Right-Click Menu
    bindMenu(m_pBtnLowerThird, [this, setLowerThirdActive](QMenu& menu) {
        menu.addAction(QStringLiteral("Edit Lower Third Text..."), this, &MasterVideoWidget::editLowerThirdText);

        QMenu* styleMenu = menu.addMenu(QStringLiteral("Banner Style"));
        styleMenu->addAction(QStringLiteral("1. Phoenix Gradient Bar"), [this, setLowerThirdActive]() { m_lowerThirdStyle = 0; setLowerThirdActive(true); });
        styleMenu->addAction(QStringLiteral("2. Rounded Club Pill"), [this, setLowerThirdActive]() { m_lowerThirdStyle = 1; setLowerThirdActive(true); });
        styleMenu->addAction(QStringLiteral("3. Minimalist Accent Line"), [this, setLowerThirdActive]() { m_lowerThirdStyle = 2; setLowerThirdActive(true); });
        styleMenu->addAction(QStringLiteral("4. Neon Glow Box"), [this, setLowerThirdActive]() { m_lowerThirdStyle = 3; setLowerThirdActive(true); });

        QMenu* presetMenu = menu.addMenu(QStringLiteral("Quick Text Presets"));
        presetMenu->addAction(QStringLiteral("PHOENIX LIVE / The Night Wolves Ent"), [this, setLowerThirdActive]() {
            m_lowerThirdTitle = QStringLiteral("PHOENIX LIVE");
            m_lowerThirdSubtitle = QStringLiteral("The Night Wolves Ent");
            setLowerThirdActive(true);
        });
        presetMenu->addAction(QStringLiteral("NOW MIXING / Live Video Set"), [this, setLowerThirdActive]() {
            m_lowerThirdTitle = QStringLiteral("NOW MIXING");
            m_lowerThirdSubtitle = QStringLiteral("Live Video Set");
            setLowerThirdActive(true);
        });
        presetMenu->addAction(QStringLiteral("REQUESTS OPEN / DM @NightWolves"), [this, setLowerThirdActive]() {
            m_lowerThirdTitle = QStringLiteral("REQUESTS OPEN");
            m_lowerThirdSubtitle = QStringLiteral("Shoutouts & Requests");
            setLowerThirdActive(true);
        });

        menu.addSeparator();
        menu.addAction(QStringLiteral("Choose Font..."), [this]() {
            bool ok = false;
            QFont f = QFontDialog::getFont(&ok, QFont(m_lowerThirdFontFamily, 16), this);
            if (ok) { m_lowerThirdFontFamily = f.family(); update(); }
        });
        menu.addAction(QStringLiteral("Choose Accent Color..."), [this]() {
            QColor c = QColorDialog::getColor(m_lowerThirdAccentColor, this);
            if (c.isValid()) { m_lowerThirdAccentColor = c; update(); }
        });

        QMenu* scaleMenu = menu.addMenu(QStringLiteral("Text & Banner Scale"));
        for (double s : {0.75, 1.0, 1.25, 1.5}) {
            scaleMenu->addAction(QStringLiteral("%1%").arg(qRound(s * 100)), [this, s]() { m_lowerThirdScale = s; update(); });
        }

        QMenu* posMenu = menu.addMenu(QStringLiteral("Snap Position"));
        posMenu->addAction(QStringLiteral("Bottom Left"), [this]() { m_lowerThirdPos = QPointF(0.04, 0.78); update(); });
        posMenu->addAction(QStringLiteral("Bottom Center"), [this]() { m_lowerThirdPos = QPointF(0.19, 0.78); update(); });
        posMenu->addAction(QStringLiteral("Bottom Right"), [this]() { m_lowerThirdPos = QPointF(0.34, 0.78); update(); });
        posMenu->addAction(QStringLiteral("Top Left"), [this]() { m_lowerThirdPos = QPointF(0.04, 0.06); update(); });
    });

    // 2. OVERLAY Right-Click Menu
    bindMenu(m_pBtnOverlay, [this, setOverlayActive](QMenu& menu) {
        menu.addAction(QStringLiteral("Style: RGB Neon Border"), [this, setOverlayActive]() { m_overlayStyle = 0; setOverlayActive(true); });
        menu.addAction(QStringLiteral("Style: Retro CRT Scanlines"), [this, setOverlayActive]() { m_overlayStyle = 1; setOverlayActive(true); });
        menu.addAction(QStringLiteral("Style: Floating Watermark Text"), [this, setOverlayActive]() { m_overlayStyle = 2; setOverlayActive(true); });
        menu.addSeparator();
        menu.addAction(QStringLiteral("Edit Watermark Text..."), [this, setOverlayActive]() {
            bool ok = false;
            QString t = QInputDialog::getText(this, QStringLiteral("Watermark Text"), QStringLiteral("Text:"), QLineEdit::Normal, m_overlayText, &ok);
            if (ok && !t.trimmed().isEmpty()) { m_overlayText = t.trimmed(); m_overlayStyle = 2; setOverlayActive(true); }
        });
        menu.addAction(QStringLiteral("Choose Watermark Font..."), [this]() {
            bool ok = false;
            QFont f = QFontDialog::getFont(&ok, QFont(m_overlayFontFamily, 16), this);
            if (ok) { m_overlayFontFamily = f.family(); update(); }
void MasterVideoWidget::setupUniqueButtonContextMenus() {
    auto bindRightClick = [](QWidget* btn, std::function<void(const QPoint&)> handler) {
        if (!btn) {
            return;
        }
        btn->setContextMenuPolicy(Qt::CustomContextMenu);
        // Disconnect any previous connections so re-building never duplicates menus
        QObject::disconnect(btn, &QWidget::customContextMenuRequested, nullptr, nullptr);
        QObject::connect(btn, &QWidget::customContextMenuRequested, btn, [btn, handler](const QPoint& pos) {
            handler(btn->mapToGlobal(pos));
        });
    };

    const QString menuStyle = QStringLiteral(
            "QMenu { background-color: #16161D; color: #EAEAEF; border: 1px solid #3C3C48; font-size: 11px; }"
            "QMenu::item { padding: 5px 14px; }"
            "QMenu::item:selected { background-color: #E85D04; color: #FFFFFF; }");

    // --- ROW 1 BUTTONS ---

    // 1. ● REC: Choose Output Folder / Resolution
    bindRightClick(m_pBtnRec, [this, menuStyle](const QPoint& globalPos) {
        QMenu menu;
        menu.setStyleSheet(menuStyle);
        QAction* openFolderAct = menu.addAction(QStringLiteral("Open Recordings Folder"));
        QAction* res720Act = menu.addAction(QStringLiteral("Resolution: 1280x720 (HD)"));
        QAction* res1080Act = menu.addAction(QStringLiteral("Resolution: 1920x1080 (Full HD)"));
        QAction* chosen = menu.exec(globalPos);
        if (chosen == openFolderAct) {
            QDesktopServices::openUrl(QUrl::fromLocalFile(
                    QStandardPaths::writableLocation(QStandardPaths::MoviesLocation)));
        } else if (chosen == res720Act) {
            m_recWidth = 1280; m_recHeight = 720;
        } else if (chosen == res1080Act) {
            m_recWidth = 1920; m_recHeight = 1080;
        }
    });

    // 2. TRANSITION: Quick Reset to Mix
    bindRightClick(m_pBtnTransitionDropdown, [this, menuStyle](const QPoint& globalPos) {
        QMenu menu;
        menu.setStyleSheet(menuStyle);
        QAction* resetAct = menu.addAction(QStringLiteral("Reset Transition to Mix"));
        if (menu.exec(globalPos) == resetAct) {
            m_transitionMode = TransitionMode::Mix;
            m_pBtnTransitionDropdown->setText(QStringLiteral("Trans: Mix ▾"));
            update();
        }
    });

    // 3. FADE: Toggle Auto-Fade Duration (1s / 2s / 4s)
    bindRightClick(m_pBtnFadeNow, [this, menuStyle](const QPoint& globalPos) {
        QMenu menu;
        menu.setStyleSheet(menuStyle);
        QAction* f1 = menu.addAction(QStringLiteral("Auto-Fade Speed: 1.0s"));
        QAction* f2 = menu.addAction(QStringLiteral("Auto-Fade Speed: 2.0s"));
        QAction* f4 = menu.addAction(QStringLiteral("Auto-Fade Speed: 4.0s"));
        QAction* chosen = menu.exec(globalPos);
        if (chosen == f1) m_fadeDurationMs = 1000;
        else if (chosen == f2) m_fadeDurationMs = 2000;
        else if (chosen == f4) m_fadeDurationMs = 4000;
    });

    // 4. PHOENIX OUT: Toggle Fullscreen / Pin Toolbar
    bindRightClick(m_pBtnProjector, [this, menuStyle](const QPoint& globalPos) {
        QMenu menu;
        menu.setStyleSheet(menuStyle);
        QAction* pinAct = menu.addAction(QStringLiteral("Pin Quick Toolbar"));
        pinAct->setCheckable(true);
        pinAct->setChecked(m_toolbarPinned);
        if (menu.exec(globalPos) == pinAct) {
            m_toolbarPinned = pinAct->isChecked();
        }
    });

    // --- ROW 2 BUTTONS ---

    // 5. CAM: Set Wi-Fi URL & Toggle PiP
    bindRightClick(m_pBtnCamDropdown, [this, menuStyle](const QPoint& globalPos) {
        QMenu menu;
        menu.setStyleSheet(menuStyle);
        QAction* urlAct = menu.addAction(QStringLiteral("Set Wi-Fi Stream URL..."));
        QAction* pipAct = menu.addAction(QStringLiteral("Picture-in-Picture (PiP) Mode"));
        pipAct->setCheckable(true);
        pipAct->setChecked(m_cameraPipMode);
        QAction* chosen = menu.exec(globalPos);
        if (chosen == urlAct) {
            bool ok = false;
            QString url = QInputDialog::getText(this, QStringLiteral("Wi-Fi Camera Stream"),
                    QStringLiteral("MJPEG URL (e.g. http://192.168.0):"),
                    QLineEdit::Normal, m_wifiStreamUrl, &ok);
            if (ok && !url.trimmed().isEmpty()) {
                m_wifiStreamUrl = url.trimmed();
                m_cameraSource = 3;
                stopUsbCamera();
                startWifiCamera(m_wifiStreamUrl);
                m_pBtnCamDropdown->setText(QStringLiteral("CAM: WI-FI ▾"));
                m_pBtnCamDropdown->setChecked(true);
                update();
            }
        } else if (chosen == pipAct) {
            m_cameraPipMode = pipAct->isChecked();
            update();
        }
    });

    // 6. LOWER 3RD: Edit Lower Third Text
    bindRightClick(m_pBtnLowerThird, [this, menuStyle](const QPoint& globalPos) {
        QMenu menu;
        menu.setStyleSheet(menuStyle);
        QAction* editAct = menu.addAction(QStringLiteral("Edit Lower Third Text..."));
        if (menu.exec(globalPos) == editAct) {
            editLowerThirdText();
        }
    });

    // 7. OVERLAY: Select Overlay Image / Reset Position
    bindRightClick(m_pBtnOverlay, [this, menuStyle](const QPoint& globalPos) {
        QMenu menu;
        menu.setStyleSheet(menuStyle);
        QAction* loadAct = menu.addAction(QStringLiteral("Load Overlay Image..."));
        QAction* resetPosAct = menu.addAction(QStringLiteral("Reset Overlay Position"));
        QAction* chosen = menu.exec(globalPos);
        if (chosen == loadAct) {
            QString file = QFileDialog::getOpenFileName(this, QStringLiteral("Select Overlay Image"),
                    QString(), QStringLiteral("Images (*.png *.jpg *.webp)"));
            if (!file.isEmpty()) {
                m_overlayPixmap.load(file);
                m_pBtnOverlay->setChecked(true);
                update();
            }
        } else if (chosen == resetPosAct) {
            m_overlayPos = QPointF(0.05, 0.05);
            update();
        }
    });

    // 8. RGB SPLASH: Edit RGB Billboard Text
    bindRightClick(m_pBtnRgbSplash, [this, menuStyle](const QPoint& globalPos) {
        QMenu menu;
        menu.setStyleSheet(menuStyle);
        QAction* editAct = menu.addAction(QStringLiteral("Edit RGB Splash Text..."));
        if (menu.exec(globalPos) == editAct) {
            bool ok = false;
            QString txt = QInputDialog::getText(this, QStringLiteral("RGB Splash Text"),
                    QStringLiteral("Enter LED Splash Message:"), QLineEdit::Normal, m_rgbSplashText, &ok);
            if (ok && !txt.isEmpty()) {
                m_rgbSplashText = txt;
                m_pBtnRgbSplash->setChecked(true);
                update();
            }
        }
    });
}

    // Left-click: Camera Source Switcher
connect(m_pBtnCamDropdown, &QPushButton::clicked, this, [this]() {
    QMenu camMenu(this);
    camMenu.setStyleSheet(QStringLiteral(
            "QMenu { background-color: #16161D; color: #EAEAEF; border: 1px solid #3C3C48; font-size: 11px; }"
            "QMenu::item { padding: 5px 14px; }"
            "QMenu::item:selected { background-color: #E85D04; color: #FFFFFF; }"));

    QAction* offAct = camMenu.addAction(QStringLiteral("Camera Off (Decks Only)"));
    QAction* cam1Act = camMenu.addAction(QStringLiteral("Camera 1 (Built-in / USB)"));
    QAction* cam2Act = camMenu.addAction(QStringLiteral("Camera 2 (External USB)"));
    QAction* wifiAct = camMenu.addAction(QStringLiteral("Camera 3 (Wi-Fi MJPEG Stream)"));
    camMenu.addSeparator();
    QAction* setUrlAct = camMenu.addAction(QStringLiteral("Set Wi-Fi Stream URL..."));

    offAct->setCheckable(true);  offAct->setChecked(m_cameraSource == 0);
    cam1Act->setCheckable(true); cam1Act->setChecked(m_cameraSource == 1);
    cam2Act->setCheckable(true); cam2Act->setChecked(m_cameraSource == 2);
    wifiAct->setCheckable(true); wifiAct->setChecked(m_cameraSource == 3);

    QAction* chosen = camMenu.exec(m_pBtnCamDropdown->mapToGlobal(
            QPoint(0, m_pBtnCamDropdown->height())));
    if (!chosen) return;

    if (chosen == setUrlAct) {
        bool ok = false;
        QString url = QInputDialog::getText(this, QStringLiteral("Wi-Fi Camera Stream"),
void MasterVideoWidget::setupUniqueButtonContextMenus() {
    auto bindMenu = [](QWidget* target, std::function<void(QMenu&)> populateFn) {
        if (!target) {
            return;
        }
        target->setContextMenuPolicy(Qt::CustomContextMenu);
        QObject::disconnect(target, &QWidget::customContextMenuRequested, nullptr, nullptr);
        QObject::connect(target, &QWidget::customContextMenuRequested, target, [target, populateFn](const QPoint& pos) {
            QMenu menu(target);
            menu.setStyleSheet(QStringLiteral(
                    "QMenu { background-color: #16161D; color: #EAEAEF; border: 1px solid #3C3C48; font-size: 11px; }"
                    "QMenu::item { padding: 5px 14px; }"
                    "QMenu::item:selected { background-color: #E85D04; color: #FFFFFF; }"));
            populateFn(menu);
            menu.exec(target->mapToGlobal(pos));
        });
    };

    auto setOverlayActive = [this](bool active) {
        if (m_pBtnOverlay) {
            m_pBtnOverlay->setChecked(active);
        }
        update();
    };

    // 1. ● REC Right-Click Menu
    bindMenu(m_pBtnRec, [this](QMenu& menu) {
        menu.addAction(QStringLiteral("Open Recordings Folder"), this, []() {
            QDesktopServices::openUrl(QUrl::fromLocalFile(
                    QStandardPaths::writableLocation(QStandardPaths::MoviesLocation)));
        });
    });

    // 2. FADE Right-Click Menu
    bindMenu(m_pBtnFadeNow, [this](QMenu& menu) {
        menu.addAction(QStringLiteral("Reset Transition to Mix"), this, [this]() {
            m_transitionMode = TransitionMode::Mix;
            syncToolbarStates();
            update();
        });
    });

    // 3. PHOENIX OUT Right-Click Menu
    bindMenu(m_pBtnProjector, [this](QMenu& menu) {
        menu.addAction(QStringLiteral("Pop Out / Close Phoenix Projector"), this, &MasterVideoWidget::toggleProjectorWindow);
    });

    // 4. LOWER 3RD Right-Click Menu
    bindMenu(m_pBtnLowerThird, [this](QMenu& menu) {
        menu.addAction(QStringLiteral("Edit Lower Third Text..."), this, &MasterVideoWidget::editLowerThirdText);
    });

    // 5. OVERLAY Right-Click Menu
    bindMenu(m_pBtnOverlay, [this, setOverlayActive](QMenu& menu) {
        menu.addAction(QStringLiteral("Style: RGB Neon Border"), [this, setOverlayActive]() {
            m_overlayStyle = 0;
            setOverlayActive(true);
        });
        menu.addAction(QStringLiteral("Style: Retro CRT Scanlines"), [this, setOverlayActive]() {
            m_overlayStyle = 1;
            setOverlayActive(true);
        });
        menu.addAction(QStringLiteral("Style: Floating Watermark Text"), [this, setOverlayActive]() {
            m_overlayStyle = 2;
            setOverlayActive(true);
        });
        menu.addSeparator();
        menu.addAction(QStringLiteral("Edit Watermark Text..."), [this, setOverlayActive]() {
            bool ok = false;
            QString t = QInputDialog::getText(this, QStringLiteral("Watermark Text"), QStringLiteral("Text:"), QLineEdit::Normal, m_overlayText, &ok);
            if (ok && !t.trimmed().isEmpty()) {
                m_overlayText = t.trimmed();
                m_overlayStyle = 2;
                setOverlayActive(true);
            }
        });
        menu.addAction(QStringLiteral("Choose Watermark Font..."), [this]() {
            bool ok = false;
            QFont f = QFontDialog::getFont(&ok, QFont(m_overlayFontFamily, 16), this);
            if (ok) {
                m_overlayFontFamily = f.family();
                update();
            }
        });
    });

    // 6. RGB SPLASH Right-Click Menu
    bindMenu(m_pBtnRgbSplash, [this](QMenu& menu) {
        menu.addAction(QStringLiteral("Edit Splash Billboard Text..."), this, &MasterVideoWidget::editSplashText);
    });

    // 7. CAM Button Left-Click & Right-Click Menu (Built-in/USB + Wi-Fi)
    auto populateCamMenu = [this](QMenu& menu) {
        QAction* offAct = menu.addAction(QStringLiteral("Camera Off (Decks Only)"));
        QAction* usb1Act = menu.addAction(QStringLiteral("Camera 1 (Built-in / USB)"));
        QAction* usb2Act = menu.addAction(QStringLiteral("Camera 2 (External USB)"));
        QAction* wifiAct = menu.addAction(QStringLiteral("Camera 3 (Wi-Fi MJPEG Stream)"));
        menu.addSeparator();
        QAction* urlAct = menu.addAction(QStringLiteral("Set Wi-Fi Stream URL..."));
        QAction* pipAct = menu.addAction(QStringLiteral("Picture-in-Picture (PiP) Mode"));

        offAct->setCheckable(true);  offAct->setChecked(m_cameraSource == 0);
        usb1Act->setCheckable(true); usb1Act->setChecked(m_cameraSource == 1);
        usb2Act->setCheckable(true); usb2Act->setChecked(m_cameraSource == 2);
        wifiAct->setCheckable(true); wifiAct->setChecked(m_cameraSource == 3);
        pipAct->setCheckable(true);  pipAct->setChecked(m_cameraPipMode);

        connect(offAct, &QAction::triggered, this, [this]() {
            stopCameraDevice();
            m_cameraSource = 0;
            if (m_pCameraSourceControl) m_pCameraSourceControl->set(0.0);
            syncToolbarStates();
            update();
        });

        connect(usb1Act, &QAction::triggered, this, [this]() {
            stopCameraDevice();
            m_cameraSource = 1;
            if (m_pCameraSourceControl) m_pCameraSourceControl->set(1.0);
            syncToolbarStates();
            update();
        });

        connect(usb2Act, &QAction::triggered, this, [this]() {
            stopCameraDevice();
            m_cameraSource = 2;
            if (m_pCameraSourceControl) m_pCameraSourceControl->set(2.0);
            syncToolbarStates();
            update();
        });

        connect(wifiAct, &QAction::triggered, this, [this]() {
            if (m_wifiCamUrl.isEmpty()) {
                m_wifiCamUrl = QStringLiteral("http://192.168.0");
            }
            startWifiCamera(m_wifiCamUrl);
        });

        connect(urlAct, &QAction::triggered, this, [this]() {
            bool ok = false;
            QString url = QInputDialog::getText(this, QStringLiteral("Wi-Fi Camera Stream"),
                    QStringLiteral("Enter MJPEG Stream URL (e.g. http://192.168.0):"),
                    QLineEdit::Normal, m_wifiCamUrl, &ok);
            if (ok && !url.trimmed().isEmpty()) {
                startWifiCamera(url.trimmed());
            }
        });

        connect(pipAct, &QAction::triggered, this, [this]() {
            m_cameraPipMode = !m_cameraPipMode;
            syncToolbarStates();
            update();
        });
    };

    bindMenu(m_pBtnCamDropdown, populateCamMenu);
    if (m_pBtnCamDropdown) {
        QObject::disconnect(m_pBtnCamDropdown, &QPushButton::clicked, nullptr, nullptr);
        QObject::connect(m_pBtnCamDropdown, &QPushButton::clicked, this, [this, populateCamMenu]() {
            QMenu camMenu(this);
            camMenu.setStyleSheet(QStringLiteral(
                    "QMenu { background-color: #16161D; color: #EAEAEF; border: 1px solid #3C3C48; font-size: 11px; }"
                    "QMenu::item { padding: 5px 14px; }"
                    "QMenu::item:selected { background-color: #E85D04; color: #FFFFFF; }"));
            populateCamMenu(camMenu);
            camMenu.exec(m_pBtnCamDropdown->mapToGlobal(QPoint(0, m_pBtnCamDropdown->height())));
        });
    }

    // 8. Video Canvas Right-Click Menu
    bindMenu(this, [this](QMenu& menu) {
        menu.addAction(QStringLiteral("Edit Lower Third Text..."), this, &MasterVideoWidget::editLowerThirdText);
        menu.addAction(QStringLiteral("Edit Splash Billboard Text..."), this, &MasterVideoWidget::editSplashText);
        menu.addSeparator();
        menu.addAction(QStringLiteral("Pop Out / Close Phoenix Projector"), this, &MasterVideoWidget::toggleProjectorWindow);
    });
}

void MasterVideoWidget::startWifiCamera(const QString& streamUrl) {
    stopCameraDevice();
    if (!m_pNetManager) {
        m_pNetManager = new QNetworkAccessManager(this);
    }

    QUrl parsedUrl = QUrl::fromUserInput(streamUrl.trimmed());
    if (!parsedUrl.isValid() || parsedUrl.host().isEmpty()) {
        qWarning() << "[PhoenixVJ] Invalid Wi-Fi Camera URL:" << streamUrl;
        return;
    }

        // Auto-append /video if user only typed IP:port (e.g. http://192.168.0.43:8080)
    if (parsedUrl.path().isEmpty() || parsedUrl.path() == QStringLiteral("/")) {
        if (parsedUrl.port() == 4747) {
            parsedUrl.setPath(QStringLiteral("/mjpegfeed"));
        } else {
            if (parsedUrl.port() == -1) {
                parsedUrl.setPort(8080);
            }
            parsedUrl.setPath(QStringLiteral("/video"));
        } // <--- 1. Closes the 'else {' block
    }     // <--- 2. Closes the outer 'if (parsedUrl.path().isEmpty() ...)' block

    m_wifiCamUrl = parsedUrl.toString();
    m_mjpegBuffer.clear();
    m_latestCameraFrame = QImage();
    m_cameraSource = 3; // 0=Off, 1=USB1, 2=USB2, 3=Wi-Fi
    if (m_pCameraSourceControl) {
        m_pCameraSourceControl->set(3.0);
    }
    syncToolbarStates();
    update();

    QNetworkRequest request(parsedUrl);
    request.setRawHeader("User-Agent", "PhoenixVJ-Mixxx/2.4");
    request.setRawHeader("Connection", "keep-alive");
    request.setAttribute(QNetworkRequest::FollowRedirectsAttribute, true);

    QPointer<QNetworkReply> reply = m_pNetManager->get(request);
    m_pWifiCamReply = reply;

    connect(reply, &QNetworkReply::readyRead, this, [this, reply]() {
        if (!reply || reply != m_pWifiCamReply) return;
        m_mjpegBuffer.append(reply->readAll());

        if (m_mjpegBuffer.size() > 2 * 1024 * 1024) {
            m_mjpegBuffer.clear();
            return;
        }

        const QByteArray soi = QByteArray::fromHex("ffd8");
        const QByteArray eoi = QByteArray::fromHex("ffd9");

        bool gotFrame = false;
        while (true) {
            int start = m_mjpegBuffer.indexOf(soi);
            if (start < 0) {
                m_mjpegBuffer.clear();
                break;
            }
            int end = m_mjpegBuffer.indexOf(eoi, start + 2);
            if (end < 0) {
                if (start > 0) m_mjpegBuffer.remove(0, start);
                break;
            }

            QByteArray jpegData = m_mjpegBuffer.mid(start, (end + 2) - start);
            m_mjpegBuffer.remove(0, end + 2);

            QImage frame;
            if (frame.loadFromData(jpegData, "JPEG")) {
                m_latestCameraFrame = frame;
                gotFrame = true;
            }
        }
        if (gotFrame) {
            update(); // Force immediate canvas repaint
        }
    });

    connect(reply, &QNetworkReply::finished, this, [this, reply]() {
        if (reply && reply->error() != QNetworkReply::NoError &&
                reply->error() != QNetworkReply::OperationCanceledError) {
            qWarning() << "[PhoenixVJ] Wi-Fi Camera stream error:" << reply->errorString();
        }
        if (reply == m_pWifiCamReply) {
            m_pWifiCamReply = nullptr;
            m_cameraSource = 0;
            if (m_pCameraSourceControl) {
                m_pCameraSourceControl->set(0.0);
            }
            syncToolbarStates();
            update();
        }
        if (reply) {
            reply->deleteLater();
        }
    });
}

void MasterVideoWidget::stopCameraDevice() {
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

MasterVideoWidget::~MasterVideoWidget() {
    if (m_pProjectorWindow) {
        m_pProjectorWindow->close();
        delete m_pProjectorWindow;
    }
    delete m_pTransitionControl;
    delete m_pUpfaderPreviewControl;
    delete m_pCueTransitionControl;
    delete m_pAutoPlayControl;
    delete m_pRandomTransitionControl;
    delete m_pBeatSyncControl;
    delete m_pCameraSourceControl;
    delete m_pLowerThirdControl;
    delete m_pOverlayControl;
    delete m_pRgbSplashControl;
}

void MasterVideoWidget::buildQuickToolbar() {
    m_pToolbarContainer = new QWidget(this);
    m_pToolbarContainer->setStyleSheet(QStringLiteral(
            "QWidget { background-color: rgba(15, 15, 20, 195); border-radius: 4px; }"
            "QPushButton, QComboBox { background-color: #121218; color: #EAEAEF; border: 1px solid #3C3C48; "
            "border-radius: 3px; font-size: 8px; font-weight: bold; padding: 1px 5px; min-height: 15px; }"
            "QPushButton:checked { background-color: #E85D04; color: #FFFFFF; border-color: #FF9E00; }"
            "QPushButton:hover, QComboBox:hover { border-color: #FF9E00; }"
            "QComboBox::drop-down { border: none; width: 12px; }"
            "QComboBox QAbstractItemView { background-color: #16161D; color: #EAEAEF; selection-background-color: #E85D04; }"));

    QVBoxLayout* mainLayout = new QVBoxLayout(m_pToolbarContainer);
    mainLayout->setContentsMargins(4, 3, 4, 3);
    mainLayout->setSpacing(3);

    // --- ROW 1 ---
    QHBoxLayout* row1 = new QHBoxLayout();
    row1->setSpacing(4);

    m_pBtnRec = new QPushButton(QStringLiteral("● REC"), m_pToolbarContainer);
    m_pBtnRec->setCheckable(true);
    m_pBtnRec->setFocusPolicy(Qt::NoFocus);
    m_pBtnRec->setStyleSheet(QStringLiteral(
            "QPushButton:checked { background-color: #D00000; color: #FFFFFF; border-color: #FF4D4D; }"));

    // Replace QComboBox m_pTransitionDropdown with QPushButton:
m_pBtnTransitionDropdown = new QPushButton(QStringLiteral("Trans: Mix ▾"), m_pToolbarContainer);
m_pBtnTransitionDropdown->setFocusPolicy(Qt::NoFocus);

connect(m_pBtnTransitionDropdown, &QPushButton::clicked, this, [this]() {
    QMenu menu(this);
    menu.setStyleSheet(QStringLiteral(
            "QMenu { background-color: #16161D; color: #EAEAEF; border: 1px solid #3C3C48; font-size: 11px; }"
            "QMenu::item { padding: 5px 14px; }"
            "QMenu::item:selected { background-color: #E85D04; color: #FFFFFF; }"));

    QAction* mixAct = menu.addAction(QStringLiteral("Trans: Mix"));
    QAction* wipeHAct = menu.addAction(QStringLiteral("Trans: Wipe H"));
    QAction* wipeVAct = menu.addAction(QStringLiteral("Trans: Wipe V"));
    QAction* cutAct = menu.addAction(QStringLiteral("Trans: Cut"));
    QAction* zoomAct = menu.addAction(QStringLiteral("Trans: Zoom"));
    menu.addSeparator();
    QAction* cueAct = menu.addAction(QStringLiteral("Option: Cue Preview"));
    QAction* autoAct = menu.addAction(QStringLiteral("Option: Auto Play"));
    QAction* randAct = menu.addAction(QStringLiteral("Option: Random Trans"));
    QAction* beatAct = menu.addAction(QStringLiteral("Option: Beat Sync"));

    cueAct->setCheckable(true);  cueAct->setChecked(m_cuePreviewEnabled);
    autoAct->setCheckable(true); autoAct->setChecked(m_autoPlayEnabled);
    randAct->setCheckable(true); randAct->setChecked(m_randomTransEnabled);
    beatAct->setCheckable(true); beatAct->setChecked(m_beatSyncEnabled);

    QAction* chosen = menu.exec(m_pBtnTransitionDropdown->mapToGlobal(
            QPoint(0, m_pBtnTransitionDropdown->height())));
    if (!chosen) return;

    if (chosen == mixAct) {
        m_transitionMode = TransitionMode::Mix;
        m_pBtnTransitionDropdown->setText(QStringLiteral("Trans: Mix ▾"));
    } else if (chosen == wipeHAct) {
        m_transitionMode = TransitionMode::WipeHorizontal;
        m_pBtnTransitionDropdown->setText(QStringLiteral("Trans: Wipe H ▾"));
    } else if (chosen == wipeVAct) {
        m_transitionMode = TransitionMode::WipeVertical;
        m_pBtnTransitionDropdown->setText(QStringLiteral("Trans: Wipe V ▾"));
    } else if (chosen == cutAct) {
        m_transitionMode = TransitionMode::Cut;
        m_pBtnTransitionDropdown->setText(QStringLiteral("Trans: Cut ▾"));
    } else if (chosen == zoomAct) {
        m_transitionMode = TransitionMode::Zoom;
        m_pBtnTransitionDropdown->setText(QStringLiteral("Trans: Zoom ▾"));
    } else if (chosen == cueAct) {
        m_cuePreviewEnabled = cueAct->isChecked();
    } else if (chosen == autoAct) {
        m_autoPlayEnabled = autoAct->isChecked();
    } else if (chosen == randAct) {
        m_randomTransEnabled = randAct->isChecked();
    } else if (chosen == beatAct) {
        m_beatSyncEnabled = beatAct->isChecked();
    }
    update();
});

        // 1. FADE button: Select Mix/Fade transition mode (waits for hardware crossfader)
    connect(m_pBtnFadeNow, &QPushButton::clicked, this, [this]() {
        m_autoFadeActive = false;
        setTransitionMode(TransitionMode::Mix);
        syncToolbarStates();
        update();
    });

    connect(m_pBtnProjector, &QPushButton::clicked, this, &MasterVideoWidget::toggleProjectorWindow);

void MasterVideoWidget::buildQuickToolbar() {
    const QString panelStyle = QStringLiteral(
            "QWidget { background-color: rgba(15, 15, 20, 210); border: 1px solid #2A2A35; border-radius: 5px; }"
            "QPushButton { background-color: #121218; color: #EAEAEF; border: 1px solid #3C3C48; "
            "border-radius: 3px; font-size: 9px; font-weight: bold; padding: 3px 4px; min-height: 20px; }"
            "QPushButton:checked { background-color: #E85D04; color: #FFFFFF; border-color: #FF9E00; }"
            "QPushButton:hover { border-color: #FF9E00; }");

    m_pLeftToolbar = new QWidget(this);
    m_pLeftToolbar->setStyleSheet(panelStyle);
    QVBoxLayout* leftLayout = new QVBoxLayout(m_pLeftToolbar);
    leftLayout->setContentsMargins(4, 5, 4, 5);
    leftLayout->setSpacing(4);

    m_pRightToolbar = new QWidget(this);
    m_pRightToolbar->setStyleSheet(panelStyle);
    QVBoxLayout* rightLayout = new QVBoxLayout(m_pRightToolbar);
    rightLayout->setContentsMargins(4, 5, 4, 5);
    rightLayout->setSpacing(4);

    // --- LEFT COLUMN: Recording, Transitions & Output ---
    m_pBtnRec = new QPushButton(QStringLiteral("● REC"), m_pLeftToolbar);
    m_pBtnRec->setCheckable(true);
    m_pBtnRec->setFocusPolicy(Qt::NoFocus);
    m_pBtnRec->setStyleSheet(QStringLiteral(
            "QPushButton:checked { background-color: #D00000; color: #FFFFFF; border-color: #FF4D4D; }"));

    m_pBtnTransitionDropdown = new QPushButton(QStringLiteral("Trans: Mix ▾"), m_pLeftToolbar);
    m_pBtnTransitionDropdown->setFocusPolicy(Qt::NoFocus);

    m_pBtnFadeNow = new QPushButton(QStringLiteral("FADE"), m_pLeftToolbar);
    m_pBtnFadeNow->setFocusPolicy(Qt::NoFocus);

    m_pBtnProjector = new QPushButton(QStringLiteral("PHOENIX OUT"), m_pLeftToolbar);
    m_pBtnProjector->setCheckable(true);
    m_pBtnProjector->setFocusPolicy(Qt::NoFocus);

    leftLayout->addWidget(m_pBtnRec);
    leftLayout->addWidget(m_pBtnTransitionDropdown);
    leftLayout->addWidget(m_pBtnFadeNow);
    leftLayout->addWidget(m_pBtnProjector);
    leftLayout->addStretch();

    // --- RIGHT COLUMN: Camera & Visual Layers ---
    m_pBtnCamDropdown = new QPushButton(QStringLiteral("CAM: OFF ▾"), m_pRightToolbar);
    m_pBtnCamDropdown->setCheckable(true);
    m_pBtnCamDropdown->setFocusPolicy(Qt::NoFocus);

    m_pBtnLowerThird = new QPushButton(QStringLiteral("LOWER 3RD"), m_pRightToolbar);
    m_pBtnLowerThird->setCheckable(true);
    m_pBtnLowerThird->setFocusPolicy(Qt::NoFocus);

    m_pBtnOverlay = new QPushButton(QStringLiteral("OVERLAY"), m_pRightToolbar);
    m_pBtnOverlay->setCheckable(true);
    m_pBtnOverlay->setFocusPolicy(Qt::NoFocus);

    m_pBtnRgbSplash = new QPushButton(QStringLiteral("RGB SPLASH"), m_pRightToolbar);
    m_pBtnRgbSplash->setCheckable(true);
    m_pBtnRgbSplash->setFocusPolicy(Qt::NoFocus);

    rightLayout->addWidget(m_pBtnCamDropdown);
    rightLayout->addWidget(m_pBtnLowerThird);
    rightLayout->addWidget(m_pBtnOverlay);
    rightLayout->addWidget(m_pBtnRgbSplash);
    rightLayout->addStretch();

    // --- SIGNALS ---

    // 1. ● REC (FFmpeg Pipe)
    connect(m_pBtnRec, &QPushButton::toggled, this, [this](bool checked) {
        if (checked) {
            QString timestamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmmss"));
            QString dir = QStandardPaths::writableLocation(QStandardPaths::MoviesLocation);
            m_recordingOutputPath = dir + QStringLiteral("/Mixxx_Video_") + timestamp + QStringLiteral(".mp4");

            m_pFfmpegProcess = new QProcess(this);
            QStringList args;
            args << QStringLiteral("-y")
                 << QStringLiteral("-f") << QStringLiteral("rawvideo")
                 << QStringLiteral("-pix_fmt") << QStringLiteral("rgba")
                 << QStringLiteral("-s") << QStringLiteral("%1x%2").arg(m_recWidth).arg(m_recHeight)
                 << QStringLiteral("-r") << QStringLiteral("30")
                 << QStringLiteral("-i") << QStringLiteral("-")
                 << QStringLiteral("-c:v") << QStringLiteral("libx264")
                 << QStringLiteral("-preset") << QStringLiteral("ultrafast")
                 << QStringLiteral("-pix_fmt") << QStringLiteral("yuv420p")
                 << m_recordingOutputPath;

            m_pFfmpegProcess->start(QStringLiteral("ffmpeg"), args);
            if (!m_pFfmpegProcess->waitForStarted(2000)) {
                qWarning() << "[PhoenixVJ] Failed to start ffmpeg recording process.";
                delete m_pFfmpegProcess;
                m_pFfmpegProcess = nullptr;
                m_pBtnRec->setChecked(false);
                m_isRecording = false;
                return;
            }
            m_isRecording = true;
        } else {
            m_isRecording = false;
            if (m_pFfmpegProcess) {
                m_pFfmpegProcess->closeWriteChannel();
                m_pFfmpegProcess->waitForFinished(3000);
                delete m_pFfmpegProcess;
                m_pFfmpegProcess = nullptr;
            }
        }
        update();
    });

    // 2. Transition Menu (Top-level QMenu so Zoom -> Beat Sync are all clickable)
    connect(m_pBtnTransitionDropdown, &QPushButton::clicked, this, [this]() {
        QMenu menu(this);
        menu.setStyleSheet(QStringLiteral(
                "QMenu { background-color: #16161D; color: #EAEAEF; border: 1px solid #3C3C48; font-size: 11px; }"
                "QMenu::item { padding: 5px 14px; }"
                "QMenu::item:selected { background-color: #E85D04; color: #FFFFFF; }"));

        QAction* mixAct = menu.addAction(QStringLiteral("Trans: Mix"));
        QAction* wipeHAct = menu.addAction(QStringLiteral("Trans: Wipe H"));
        QAction* wipeVAct = menu.addAction(QStringLiteral("Trans: Wipe V"));
        QAction* cutAct = menu.addAction(QStringLiteral("Trans: Cut"));
        QAction* zoomAct = menu.addAction(QStringLiteral("Trans: Zoom"));
        QAction* lumaAct = menu.addAction(QStringLiteral("Trans: Luma Fade"));
        QAction* slideAct = menu.addAction(QStringLiteral("Trans: Slide Push"));
        QAction* glitchAct = menu.addAction(QStringLiteral("Trans: RGB Glitch"));
        menu.addSeparator();
        QAction* cueAct = menu.addAction(QStringLiteral("Option: Cue Preview"));
        QAction* autoAct = menu.addAction(QStringLiteral("Option: Auto Play"));
        QAction* randAct = menu.addAction(QStringLiteral("Option: Random Trans"));
        QAction* beatAct = menu.addAction(QStringLiteral("Option: Beat Sync"));

        cueAct->setCheckable(true);  cueAct->setChecked(m_cueTransition);
        autoAct->setCheckable(true); autoAct->setChecked(m_autoPlayEnabled);
        randAct->setCheckable(true); randAct->setChecked(m_randomTransition);
        beatAct->setCheckable(true); beatAct->setChecked(m_beatSyncEnabled);

        QAction* chosen = menu.exec(m_pBtnTransitionDropdown->mapToGlobal(
                QPoint(0, m_pBtnTransitionDropdown->height())));
        if (!chosen) return;

        if (chosen == mixAct) setTransitionMode(TransitionMode::Mix);
        else if (chosen == wipeHAct) setTransitionMode(TransitionMode::WipeHorizontal);
        else if (chosen == wipeVAct) setTransitionMode(TransitionMode::WipeVertical);
        else if (chosen == cutAct) setTransitionMode(TransitionMode::Cut);
        else if (chosen == zoomAct) setTransitionMode(TransitionMode::Zoom);
        else if (chosen == lumaAct) setTransitionMode(TransitionMode::LumaFade);
        else if (chosen == slideAct) setTransitionMode(TransitionMode::SlidePush);
        else if (chosen == glitchAct) setTransitionMode(TransitionMode::RgbGlitch);
        else if (chosen == cueAct) {
            m_cueTransition = cueAct->isChecked();
            if (m_pCueTransitionControl) m_pCueTransitionControl->set(m_cueTransition ? 1.0 : 0.0);
        } else if (chosen == autoAct) {
            m_autoPlayEnabled = autoAct->isChecked();
            if (m_pAutoPlayControl) m_pAutoPlayControl->set(m_autoPlayEnabled ? 1.0 : 0.0);
        } else if (chosen == randAct) {
            m_randomTransition = randAct->isChecked();
            if (m_pRandomTransitionControl) m_pRandomTransitionControl->set(m_randomTransition ? 1.0 : 0.0);
        } else if (chosen == beatAct) {
            m_beatSyncEnabled = beatAct->isChecked();
            if (m_pBeatSyncControl) m_pBeatSyncControl->set(m_beatSyncEnabled ? 1.0 : 0.0);
        }
        syncToolbarStates();
        update();
    });

    // 3. FADE Button
    connect(m_pBtnFadeNow, &QPushButton::clicked, this, &MasterVideoWidget::triggerAutoTransition);

    // 4. PHOENIX OUT Projector Toggle
    connect(m_pBtnProjector, &QPushButton::clicked, this, &MasterVideoWidget::toggleProjectorWindow);

    // 5. Layer Toggles
    connect(m_pBtnLowerThird, &QPushButton::toggled, this, [this](bool checked) {
        m_lowerThirdEnabled = checked;
        if (m_pLowerThirdControl) m_pLowerThirdControl->set(checked ? 1.0 : 0.0);
        update();
    });
    connect(m_pBtnOverlay, &QPushButton::toggled, this, [this](bool checked) {
        m_overlayEnabled = checked;
        if (m_pOverlayControl) m_pOverlayControl->set(checked ? 1.0 : 0.0);
        update();
    });
    connect(m_pBtnRgbSplash, &QPushButton::toggled, this, [this](bool checked) {
        m_rgbSplashEnabled = checked;
        if (m_pRgbSplashControl) m_pRgbSplashControl->set(checked ? 1.0 : 0.0);
        update();
    });

    setupUniqueButtonContextMenus();
    syncToolbarStates();
    updateToolbarGeometry();
}

void MasterVideoWidget::syncToolbarStates() {
    if (!m_pToolbarContainer) {
        return;
    }
    int modeIdx = static_cast<int>(m_transition);
    if (m_pTransitionDropdown && m_pTransitionDropdown->currentIndex() != modeIdx) {
        m_pTransitionDropdown->setCurrentIndex(modeIdx);
    }

    if (m_pBtnCamDropdown) {
        m_pBtnCamDropdown->setChecked(m_cameraSource > 0);
        if (m_cameraSource == 0) m_pBtnCamDropdown->setText(QStringLiteral("CAM: OFF ▾"));
        else if (m_cameraSource == 1) m_pBtnCamDropdown->setText(QStringLiteral("CAM 1 ▾"));
        else if (m_cameraSource == 2) m_pBtnCamDropdown->setText(QStringLiteral("CAM 2 ▾"));
        else m_pBtnCamDropdown->setText(QStringLiteral("WIFI CAM ▾"));
    }

    if (m_pBtnLowerThird) m_pBtnLowerThird->setChecked(m_lowerThirdEnabled);
    if (m_pBtnOverlay) m_pBtnOverlay->setChecked(m_overlayEnabled);
    if (m_pBtnRgbSplash) m_pBtnRgbSplash->setChecked(m_rgbSplashEnabled);
    if (m_pBtnProjector) m_pBtnProjector->setChecked(m_pProjectorWindow && m_pProjectorWindow->isVisible());
}

void MasterVideoWidget::updateToolbarGeometry() {
    if (!m_pToolbarContainer) {
        return;
    }
    const int barHeight = 42;
    int y = height() - barHeight - 2;
    if (y < 0) {
        y = 0;
    }
    m_pToolbarContainer->setGeometry(2, y, qMax(140, width() - 4), qMin(barHeight, height()));
    m_pToolbarContainer->setVisible(m_toolbarPinned || underMouse());
}

void MasterVideoWidget::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    updateToolbarGeometry();
}

void MasterVideoWidget::enterEvent(QEvent* event) {
    QWidget::enterEvent(event);
    if (m_pToolbarContainer) {
        m_pToolbarContainer->show();
    }
}

void MasterVideoWidget::leaveEvent(QEvent* event) {
    QWidget::leaveEvent(event);
    if (m_pToolbarContainer && !m_toolbarPinned) {
        m_pToolbarContainer->hide();
    }
}

void MasterVideoWidget::editLowerThirdText() {
    bool ok1 = false;
    QString title = QInputDialog::getText(
            this,
            QStringLiteral("Lower Third Headline"),
            QStringLiteral("Headline text:"),
            QLineEdit::Normal,
            m_lowerThirdTitle,
            &ok1);
    if (ok1 && !title.trimmed().isEmpty()) {
        m_lowerThirdTitle = title.trimmed();
    }

    bool ok2 = false;
    QString sub = QInputDialog::getText(
            this,
            QStringLiteral("Lower Third Subtitle"),
            QStringLiteral("Subtitle / DJ Handle:"),
            QLineEdit::Normal,
            m_lowerThirdSubtitle,
            &ok2);
    if (ok2) {
        m_lowerThirdSubtitle = sub.trimmed();
    }
    m_lowerThirdEnabled = true;
    if (m_pLowerThirdControl) m_pLowerThirdControl->set(1.0);
    update();
}

void MasterVideoWidget::editSplashText() {
    bool ok = false;
    QString txt = QInputDialog::getMultiLineText(
            this,
            QStringLiteral("RGB Billboard Splash Text"),
            QStringLiteral("Enter full-screen billboard message:"),
            m_rgbSplashText,
            &ok);
    if (ok && !txt.trimmed().isEmpty()) {
        m_rgbSplashText = txt.trimmed();
        m_rgbSplashEnabled = true;
        if (m_pRgbSplashControl) m_pRgbSplashControl->set(1.0);
        update();
    }
}

void MasterVideoWidget::triggerAutoTransition() {
    if (!m_pCrossfader) {
        return;
    }
    if (m_randomTransition) {
        int randMode = QRandomGenerator::global()->bounded(5);
        setTransitionMode(static_cast<TransitionMode>(randMode));
    }
    double current = m_pCrossfader->get();
    m_autoFadeStart = current;
    m_autoFadeTarget = (current <= 0.0) ? 1.0 : -1.0;
    m_autoFadeProgress = 0.0;
    m_autoFadeActive = true;

    if (m_autoPlayEnabled) {
        if (m_autoFadeTarget > 0.0 && m_pPlay2 && m_pPlay2->get() < 0.5) {
            m_pPlay2->set(1.0);
        } else if (m_autoFadeTarget < 0.0 && m_pPlay1 && m_pPlay1->get() < 0.5) {
            m_pPlay1->set(1.0);
        }
    }
}

void MasterVideoWidget::setTransitionMode(TransitionMode mode) {
    m_transition = mode;
    if (m_pTransitionControl) {
        m_pTransitionControl->set(static_cast<double>(mode));
    }
    syncToolbarStates();
    update();
}
void MasterVideoWidget::toggleProjectorWindow() {
    if (m_pProjectorWindow && m_pProjectorWindow->isVisible()) {
        m_pProjectorWindow->close();
        syncToolbarStates();
        return;
    }

    if (!m_pProjectorWindow) {
        m_pProjectorWindow = new ProjectorWindow(this);
        connect(m_pProjectorWindow, &ProjectorWindow::windowClosed, this, [this]() {
            m_pProjectorWindow->deleteLater();
            m_pProjectorWindow = nullptr;
            syncToolbarStates();
        });
    }

    m_pProjectorWindow->show();
    m_pProjectorWindow->raise();
    m_pProjectorWindow->activateWindow();
    syncToolbarStates();
}

void MasterVideoWidget::mouseDoubleClickEvent(QMouseEvent* event) {
    Q_UNUSED(event);
    toggleProjectorWindow();
}

void MasterVideoWidget::contextMenuEvent(QContextMenuEvent* event) {
    QMenu menu(this);

    QAction* editSplashAct = menu.addAction(QStringLiteral("Edit RGB Billboard Splash Text..."));
    connect(editSplashAct, &QAction::triggered, this, &MasterVideoWidget::editSplashText);

    QAction* editL3Act = menu.addAction(QStringLiteral("Edit Lower Third Text..."));
    connect(editL3Act, &QAction::triggered, this, &MasterVideoWidget::editLowerThirdText);

    QAction* cycleOverlayAct = menu.addAction(QStringLiteral("Cycle Overlay Style (Neon / Scanlines / Phoenix)"));
    connect(cycleOverlayAct, &QAction::triggered, this, [this]() {
        m_overlayStyle = (m_overlayStyle + 1) % 3;
        m_overlayEnabled = true;
        if (m_pOverlayControl) m_pOverlayControl->set(1.0);
        update();
    });

    menu.addSeparator();

    QAction* popOutAct = menu.addAction(
            (m_pProjectorWindow && m_pProjectorWindow->isVisible())
                    ? QStringLiteral("Close Phoenix Projector Window")
                    : QStringLiteral("Pop Out Phoenix Projector Window"));
    connect(popOutAct, &QAction::triggered, this, &MasterVideoWidget::toggleProjectorWindow);

    QAction* pinToolbarAct = menu.addAction(QStringLiteral("Pin Quick Access Bar"));
    pinToolbarAct->setCheckable(true);
    pinToolbarAct->setChecked(m_toolbarPinned);
    connect(pinToolbarAct, &QAction::triggered, this, [this](bool checked) {
        m_toolbarPinned = checked;
        updateToolbarGeometry();
    });

    menu.exec(event->globalPos());
}
void MasterVideoWidget::renderComposite(QPainter& painter, const QRect& targetRect, bool isProjectorOutput) {
    painter.fillRect(targetRect, Qt::black);

    double xfader = m_pCrossfader ? qBound(0.0, (m_pCrossfader->get() + 1.0) * 0.5, 1.0) : 0.5;
    double upfader1 = m_pVol1 ? qBound(0.0, m_pVol1->get(), 1.0) : 1.0;
    double upfader2 = m_pVol2 ? qBound(0.0, m_pVol2->get(), 1.0) : 1.0;


    if (!VideoWidget::isUpfaderPreviewEnabled()) {
        upfader1 = 1.0;
        upfader2 = 1.0;
    }

    // If CUE preview is active on the main deck preview (not projector), preview the incoming deck
    if (!isProjectorOutput && m_cueTransition) {
        xfader = (xfader < 0.5) ? 1.0 : 0.0;
    }

    QImage frame1 = VideoWidget::getLatestFrame(0);
    QImage frame2 = VideoWidget::getLatestFrame(1);

    // Full-screen camera background when not in PiP mode
    if (m_cameraSource > 0 && !m_cameraPipMode) {
        renderCameraLayer(painter, targetRect);
    }

    int mode = static_cast<int>(m_transition);
    if (mode == 0) {
        // 0: Smooth Crossfade / Mix
        drawCentered(painter, targetRect, frame1, (1.0 - xfader) * upfader1);
        drawCentered(painter, targetRect, frame2, xfader * upfader2);
    } else if (mode == 1) {
        // 1: Horizontal Wipe
        drawCentered(painter, targetRect, frame1, upfader1);
        int splitX = qRound(targetRect.width() * xfader);
        if (splitX > 0 && !frame2.isNull()) {
            painter.save();
            painter.setClipRect(QRect(targetRect.x(), targetRect.y(), splitX, targetRect.height()));
            drawCentered(painter, targetRect, frame2, upfader2);
            painter.restore();
        }
    } else if (mode == 2) {
        // 2: Vertical Wipe
        drawCentered(painter, targetRect, frame1, upfader1);
        int splitY = qRound(targetRect.height() * xfader);
        if (splitY > 0 && !frame2.isNull()) {
            painter.save();
            painter.setClipRect(QRect(targetRect.x(), targetRect.y(), targetRect.width(), splitY));
            drawCentered(painter, targetRect, frame2, upfader2);
            painter.restore();
        }
    } else if (mode == 3) {
        // 3: Push / Slide Left
        int offset = qRound(targetRect.width() * xfader);
        drawCentered(painter, targetRect.translated(-offset, 0), frame1, upfader1);
        drawCentered(painter, targetRect.translated(targetRect.width() - offset, 0), frame2, upfader2);
    } else if (mode == 4) {
        // 4: Hard Cut at center
        if (xfader < 0.5) {
            drawCentered(painter, targetRect, frame1, upfader1);
        } else {
            drawCentered(painter, targetRect, frame2, upfader2);
        }
    } else if (mode == 5) {
        // 5: Zoom / Iris Expand
        drawCentered(painter, targetRect, frame1, upfader1);
        if (xfader > 0.01 && !frame2.isNull()) {
            int w = qRound(targetRect.width() * xfader);
            int h = qRound(targetRect.height() * xfader);
            QRect zoomRect(targetRect.center().x() - w / 2, targetRect.center().y() - h / 2, w, h);
            painter.save();
            painter.setClipRect(zoomRect);
            drawCentered(painter, targetRect, frame2, upfader2);
            painter.restore();
        }
    } else if (mode == 6) {
        // 6: Dip to Black
        if (xfader < 0.5) {
            drawCentered(painter, targetRect, frame1, (1.0 - xfader * 2.0) * upfader1);
        } else {
            drawCentered(painter, targetRect, frame2, ((xfader - 0.5) * 2.0) * upfader2);
        }
    } else {
        // 7: Split / Barn Doors
        drawCentered(painter, targetRect, frame1, upfader1);
        int halfW = qRound((targetRect.width() * 0.5) * xfader);
        if (halfW > 0 && !frame2.isNull()) {
            painter.save();
            QRegion doors(QRect(targetRect.x(), targetRect.y(), halfW, targetRect.height()));
            doors += QRect(targetRect.right() - halfW + 1, targetRect.y(), halfW, targetRect.height());
            painter.setClipRegion(doors);
            drawCentered(painter, targetRect, frame2, upfader2);
            painter.restore();
        }
    }

    // Picture-in-Picture camera layer on top of decks
    if (m_cameraSource > 0 && m_cameraPipMode) {
        renderCameraLayer(painter, targetRect);
    }

    renderOverlayLayer(painter, targetRect);
    renderLowerThirdLayer(painter, targetRect);
    renderRgbSplashLayer(painter, targetRect);

    if (!isProjectorOutput && m_cueTransition) {
        painter.save();
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(217, 83, 79, 220));
        painter.drawRoundedRect(QRect(targetRect.x() + 6, targetRect.y() + 6, 74, 16), 3, 3);
        painter.setPen(Qt::white);
        QFont f = painter.font();
        f.setPointSize(8);
        f.setBold(true);
        painter.setFont(f);
        painter.drawText(QRect(targetRect.x() + 6, targetRect.y() + 6, 74, 16), Qt::AlignCenter, QStringLiteral("CUE PREVIEW"));
        painter.restore();
    }
}

void MasterVideoWidget::paintEvent(QPaintEvent* event) {
    Q_UNUSED(event);
    QPainter painter(this);
    renderComposite(painter, rect(), false);
}

void MasterVideoWidget::drawCentered(
        QPainter& painter,
        const QRect& targetRect,
        const QImage& img,
        double opacity) {
    if (img.isNull() || opacity <= 0.001) {
        return;
    }

    QSize scaledSize = img.size().scaled(targetRect.size(), Qt::KeepAspectRatioByExpanding);
    int x = targetRect.x() + (targetRect.width() - scaledSize.width()) / 2;
    int y = targetRect.y() + (targetRect.height() - scaledSize.height()) / 2;

    painter.save();
    painter.setOpacity(qBound(0.0, opacity, 1.0));
    painter.drawImage(QRect(x, y, scaledSize.width(), scaledSize.height()), img);
    painter.restore();
}

void MasterVideoWidget::renderCameraLayer(QPainter& painter, const QRect& targetRect) {
    if (m_cameraSource <= 0) {
        m_lastCameraPipRect = QRect();
        return;
    }

    QRect drawRect = targetRect;
    if (m_cameraPipMode) {
        int pipW = qRound(targetRect.width() * m_cameraPipSize.width());
        int pipH = qRound(targetRect.height() * m_cameraPipSize.height());
        int pipX = targetRect.left() + qRound(m_cameraPipPos.x() * targetRect.width());
        int pipY = targetRect.top() + qRound(m_cameraPipPos.y() * targetRect.height());
        drawRect = QRect(pipX, pipY, pipW, pipH);
        m_lastCameraPipRect = drawRect;
    } else {
        m_lastCameraPipRect = QRect();
    }

    painter.save();
    if (!m_latestCameraFrame.isNull()) {
        drawCentered(painter, drawRect, m_latestCameraFrame, 1.0);
    } else {
        painter.fillRect(drawRect, QColor(14, 18, 28));
        painter.setPen(Qt::white);
        painter.drawText(drawRect, Qt::AlignCenter, QStringLiteral("CONNECTING CAMERA..."));
    }

    if (m_cameraPipMode) {
        painter.setPen(QPen(m_lowerThirdAccentColor, qMax(2, targetRect.width() / 320)));
        painter.setBrush(Qt::NoBrush);
        painter.drawRect(drawRect);
    }
    painter.restore();
}

void MasterVideoWidget::renderOverlayLayer(QPainter& painter, const QRect& targetRect) {
    if (!m_overlayEnabled) {
        m_lastOverlayTextRect = QRect();
        return;
    }
    painter.save();
    double scale = qMax(0.25, static_cast<double>(targetRect.height()) / 720.0) * m_overlayScale;

    if (m_overlayStyle == 0) {
        m_lastOverlayTextRect = QRect();
        QColor neon = QColor::fromHsv(m_rgbPhase, 255, 255);
        QPen pen(neon, qMax(3, qRound(6.0 * scale)));
        painter.setPen(pen);
        painter.drawRect(targetRect.adjusted(6, 6, -6, -6));
    } else if (m_overlayStyle == 1) {
        m_lastOverlayTextRect = QRect();
        painter.setPen(QColor(0, 0, 0, 75));
        for (int y = targetRect.top(); y < targetRect.bottom(); y += 4) {
            painter.drawLine(targetRect.left(), y, targetRect.right(), y);
        }
    } else {
        QFont f(m_overlayFontFamily);
        f.setPixelSize(qMax(10, qRound(28.0 * scale)));
        f.setBold(true);
        painter.setFont(f);

        QFontMetrics fm(f);
        int textW = fm.horizontalAdvance(m_overlayText) + qRound(16.0 * scale);
        int textH = fm.height() + qRound(8.0 * scale);
        int x = targetRect.left() + qRound(m_overlayTextPos.x() * targetRect.width());
        int y = targetRect.top() + qRound(m_overlayTextPos.y() * targetRect.height());

        m_lastOverlayTextRect = QRect(x, y, textW, textH);
        painter.setPen(m_overlayColor);
        painter.drawText(m_lastOverlayTextRect, Qt::AlignCenter, m_overlayText);
    }
    painter.restore();
}

void MasterVideoWidget::renderLowerThirdLayer(QPainter& painter, const QRect& targetRect) {
    if (!m_lowerThirdEnabled) {
        m_lastLowerThirdRect = QRect();
        return;
    }
    painter.save();
    double scale = qMax(0.25, static_cast<double>(targetRect.height()) / 720.0) * m_lowerThirdScale;

    int barH = qMax(32, qRound(92.0 * scale));
    int barW = qBound(140, qRound(targetRect.width() * 0.60 * m_lowerThirdScale), qRound(targetRect.width() * 0.92));
    int x = targetRect.left() + qRound(m_lowerThirdPos.x() * targetRect.width());
    int y = targetRect.top() + qRound(m_lowerThirdPos.y() * targetRect.height());

    QRect bannerRect(x, y, barW, barH);
    m_lastLowerThirdRect = bannerRect;

    if (m_lowerThirdStyle == 1) {
        // Style 1: Rounded Club Pill
        painter.setPen(QPen(m_lowerThirdAccentColor, qMax(2, qRound(3.0 * scale))));
        painter.setBrush(QColor(15, 15, 22, 225));
        painter.drawRoundedRect(bannerRect, barH / 2.0, barH / 2.0);
    } else if (m_lowerThirdStyle == 2) {
        // Style 2: Minimalist Accent Line
        painter.setPen(Qt::NoPen);
        painter.setBrush(m_lowerThirdAccentColor);
        painter.drawRect(QRect(x, y, qMax(4, qRound(6.0 * scale)), barH));
    } else if (m_lowerThirdStyle == 3) {
        // Style 3: Neon Glow Box
        QColor neon = QColor::fromHsv(m_rgbPhase, 255, 255);
        painter.setPen(QPen(neon, qMax(2, qRound(3.0 * scale))));
        painter.setBrush(QColor(10, 10, 16, 215));
        painter.drawRect(bannerRect);
    } else {
        // Style 0: Default Phoenix Gradient Bar
        QLinearGradient grad(bannerRect.topLeft(), bannerRect.topRight());
        grad.setColorAt(0.0, QColor(m_lowerThirdAccentColor.red(), m_lowerThirdAccentColor.green(), m_lowerThirdAccentColor.blue(), 230));
        grad.setColorAt(0.7, QColor(20, 20, 28, 225));
        grad.setColorAt(1.0, QColor(20, 20, 28, 0));
        painter.setPen(Qt::NoPen);
        painter.setBrush(grad);
        painter.drawRoundedRect(bannerRect, 4, 4);

        painter.setBrush(QColor::fromHsv(m_rgbPhase, 240, 255));
        painter.drawRect(QRect(x, y, qMax(3, qRound(5.0 * scale)), barH));
    }

    int padLeft = qRound(16.0 * scale);
    int maxTextW = barW - padLeft - qRound(12.0 * scale);

    // Title Font with Auto-Fit Shrinking
    QFont titleFont(m_lowerThirdFontFamily);
    titleFont.setPixelSize(qMax(10, qRound(32.0 * scale)));
    titleFont.setBold(true);
    QFontMetrics fmTitle(titleFont);
    if (fmTitle.horizontalAdvance(m_lowerThirdTitle) > maxTextW && maxTextW > 20) {
        double ratio = static_cast<double>(maxTextW) / fmTitle.horizontalAdvance(m_lowerThirdTitle);
        titleFont.setPixelSize(qMax(9, qRound(titleFont.pixelSize() * ratio)));
    }
    painter.setPen(Qt::white);
    painter.setFont(titleFont);
    painter.drawText(QRect(x + padLeft, y + 2, maxTextW, barH / 2), Qt::AlignLeft | Qt::AlignVCenter, m_lowerThirdTitle);

    // Subtitle Font with Auto-Fit Shrinking
    QFont subFont(m_lowerThirdFontFamily);
    subFont.setPixelSize(qMax(8, qRound(20.0 * scale)));
    QFontMetrics fmSub(subFont);
    if (fmSub.horizontalAdvance(m_lowerThirdSubtitle) > maxTextW && maxTextW > 20) {
        double ratio = static_cast<double>(maxTextW) / fmSub.horizontalAdvance(m_lowerThirdSubtitle);
        subFont.setPixelSize(qMax(8, qRound(subFont.pixelSize() * ratio)));
    }
    painter.setPen(QColor(255, 220, 160));
    painter.setFont(subFont);
    painter.drawText(QRect(x + padLeft, y + (barH / 2), maxTextW, barH / 2 - 2), Qt::AlignLeft | Qt::AlignVCenter, m_lowerThirdSubtitle);
    painter.restore();
}

void MasterVideoWidget::renderRecBadge(QPainter& painter, const QRect& targetRect) {
    if (!m_isRecording) return;
    painter.save();
    double scale = qMax(0.3, static_cast<double>(targetRect.height()) / 720.0);
    int badgeW = qRound(95.0 * scale);
    int badgeH = qRound(30.0 * scale);
    QRect badgeRect(targetRect.left() + qRound(16.0 * scale), targetRect.top() + qRound(16.0 * scale), badgeW, badgeH);

    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(15, 15, 20, 200));
    painter.drawRoundedRect(badgeRect, 6, 6);

    // Pulsing red dot
    int alpha = (m_rgbPhase % 180 < 90) ? 255 : 90;
    painter.setBrush(QColor(230, 20, 20, alpha));
    int dotSize = qRound(12.0 * scale);
    painter.drawEllipse(badgeRect.left() + qRound(10.0 * scale), badgeRect.center().y() - dotSize / 2, dotSize, dotSize);

    painter.setPen(Qt::white);
    QFont f(QStringLiteral("Arial"), qMax(8, qRound(14.0 * scale)), QFont::Bold);
    painter.setFont(f);
    painter.drawText(badgeRect.adjusted(dotSize + qRound(14.0 * scale), 0, -4, 0), Qt::AlignVCenter | Qt::AlignLeft, QStringLiteral("REC"));
    painter.restore();
}

void MasterVideoWidget::renderRgbSplashLayer(QPainter& painter, const QRect& targetRect) {
    if (!m_rgbSplashEnabled || m_rgbSplashText.isEmpty()) {
        return;
    }
    painter.save();

    painter.fillRect(targetRect, QColor(5, 5, 10, 195));

    const int cols = qBound(48, targetRect.width() / 7, 140);
    const int rows = qBound(24, targetRect.height() / 7, 80);

    QImage textMask(cols, rows, QImage::Format_ARGB32_Premultiplied);
    textMask.fill(Qt::transparent);

    {
        QPainter maskPainter(&textMask);
        maskPainter.setPen(Qt::white);

        int fontSize = qMax(8, rows / 3);
        QFont ledFont(m_rgbSplashFontFamily, fontSize, QFont::Bold);
        ledFont.setStyleStrategy(QFont::NoAntialias);
        maskPainter.setFont(ledFont);

        QRect maskRect(2, 2, cols - 4, rows - 4);
        QRect bounds = maskPainter.boundingRect(maskRect, Qt::AlignCenter | Qt::TextWordWrap, m_rgbSplashText);
        while ((bounds.width() > cols - 4 || bounds.height() > rows - 4) && fontSize > 6) {
            fontSize--;
            ledFont.setPointSize(fontSize);
            maskPainter.setFont(ledFont);
            bounds = maskPainter.boundingRect(maskRect, Qt::AlignCenter | Qt::TextWordWrap, m_rgbSplashText);
        }

        maskPainter.drawText(maskRect, Qt::AlignCenter | Qt::TextWordWrap, m_rgbSplashText);
    }

    const double cellW = static_cast<double>(targetRect.width()) / cols;
    const double cellH = static_cast<double>(targetRect.height()) / rows;
    const double dotRadius = qMin(cellW, cellH) * 0.38;

    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setPen(Qt::NoPen);

    for (int r = 0; r < rows; ++r) {
        const QRgb* scanLine = reinterpret_cast<const QRgb*>(textMask.constScanLine(r));
        for (int c = 0; c < cols; ++c) {
            double cx = targetRect.left() + (c + 0.5) * cellW;
            double cy = targetRect.top() + (r + 0.5) * cellH;
            bool isLit = qAlpha(scanLine[c]) > 100;

            if (isLit) {
                int hue = (m_rgbPhase + (c * 5) + (r * 7)) % 360;
                QColor bulbColor = QColor::fromHsv(hue, 255, 255);
                QColor glowColor = QColor::fromHsv(hue, 220, 255, 95);

                painter.setBrush(glowColor);
                painter.drawEllipse(QPointF(cx, cy), dotRadius * 1.55, dotRadius * 1.55);

                painter.setBrush(bulbColor);
                painter.drawEllipse(QPointF(cx, cy), dotRadius, dotRadius);
            } else {
                painter.setBrush(QColor(28, 28, 36, 120));
                painter.drawEllipse(QPointF(cx, cy), dotRadius * 0.65, dotRadius * 0.65);
            }
        }
    }

    painter.restore();
}

void MasterVideoWidget::mousePressEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton) {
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
    if (m_dragTarget != DragTarget::None && width() > 0 && height() > 0) {
        QPointF newTopLeft = QPointF(event->pos()) - m_dragOffset;
        double normX = qBound(0.0, newTopLeft.x() / width(), 0.90);
        double normY = qBound(0.0, newTopLeft.y() / height(), 0.90);

        if (m_dragTarget == DragTarget::LowerThird)       m_lowerThirdPos = QPointF(normX, normY);
        else if (m_dragTarget == DragTarget::OverlayText) m_overlayTextPos = QPointF(normX, normY);
        else if (m_dragTarget == DragTarget::CameraPip)   m_cameraPipPos = QPointF(normX, normY);

        update();
        return;
    }
    QWidget::mouseMoveEvent(event);
}

void MasterVideoWidget::mouseReleaseEvent(QMouseEvent* event) {
    if (m_dragTarget != DragTarget::None) {
        m_dragTarget = DragTarget::None;
        setCursor(Qt::ArrowCursor);
    }
    QWidget::mouseReleaseEvent(event);
}
