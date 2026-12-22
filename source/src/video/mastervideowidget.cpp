#include "video/mastervideowidget.h"

#include <QApplication>
#include <QCheckBox>
#include <QColorDialog>
#include <QDateTime>
#include <QDesktopServices>
#include <QDesktopWidget>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFontComboBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QMetaObject>
#include <QMutexLocker>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QProcess>
#include <QPushButton>
#include <QRandomGenerator>
#include <QScreen>
#include <QSettings>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStandardPaths>
#include <QTabWidget>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <QWindow>
#include <QtGlobal>
#include <cmath>
#include <functional>

#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
#include <QtMultimedia/QAbstractVideoSurface>
#include <QtMultimedia/QCamera>
#include <QtMultimedia/QCameraImageCapture>
#include <QtMultimedia/QCameraInfo>
#include <QtMultimedia/QVideoFrame>
#include <QtMultimedia/QVideoSurfaceFormat>
#endif

#include "video/videodecoder.h"
#include "video/videowidget.h"

namespace {

QRect compute16x9Canvas(const QRect& bounds) {
    if (bounds.width() <= 0 || bounds.height() <= 0) {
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
    int x = bounds.x() + (bounds.width() - w) / 2;
    int y = bounds.y() + (bounds.height() - h) / 2;
    return QRect(x, y, w, h);
}

QString transitionModeLabel(MasterVideoWidget::TransitionMode mode) {
    switch (static_cast<int>(mode)) {
        case 0: return QStringLiteral("Mix");
        case 1: return QStringLiteral("Wipe H");
        case 2: return QStringLiteral("Wipe V");
        case 3: return QStringLiteral("Cut");
        case 4: return QStringLiteral("Zoom");
        case 5: return QStringLiteral("Luma");
        case 6: return QStringLiteral("Slide");
        case 7: return QStringLiteral("Glitch");
        default: return QStringLiteral("Mix");
    }
}

#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
class CameraFrameSurface : public QAbstractVideoSurface {
  public:
    explicit CameraFrameSurface(std::function<void(const QImage&)> onFrame, QObject* parent = nullptr)
            : QAbstractVideoSurface(parent),
              m_onFrame(std::move(onFrame)) {
    }

    QList<QVideoFrame::PixelFormat> supportedPixelFormats(
            QAbstractVideoBuffer::HandleType type = QAbstractVideoBuffer::NoHandle) const override {
        if (type == QAbstractVideoBuffer::NoHandle) {
            return {
                    QVideoFrame::Format_RGB32,
                    QVideoFrame::Format_ARGB32,
                    QVideoFrame::Format_ARGB32_Premultiplied,
                    QVideoFrame::Format_RGB24,
                    QVideoFrame::Format_BGRA32,
                    QVideoFrame::Format_BGR32,
                    QVideoFrame::Format_YUV420P,
                    QVideoFrame::Format_NV12};
        }
        return {};
    }

    bool present(const QVideoFrame& frame) override {
        if (!frame.isValid()) {
            return false;
        }
        QVideoFrame copy(frame);
        if (!copy.map(QAbstractVideoBuffer::ReadOnly)) {
            return false;
        }
        QImage::Format imgFmt = QVideoFrame::imageFormatFromPixelFormat(copy.pixelFormat());
        QImage img;
        if (imgFmt != QImage::Format_Invalid) {
            img = QImage(copy.bits(), copy.width(), copy.height(), copy.bytesPerLine(), imgFmt).copy();
        }
        copy.unmap();
        if (!img.isNull() && m_onFrame) {
            m_onFrame(img);
        }
        return true;
    }

  private:
    std::function<void(const QImage&)> m_onFrame;
};
#endif

} // namespace

// ============================================================================
// ProjectorWindow Implementation
// ============================================================================

ProjectorWindow::ProjectorWindow(MasterVideoWidget* pMaster, QWidget* parent)
        : QWidget(parent, Qt::Window),
          m_pMaster(pMaster) {
    setWindowTitle(QStringLiteral("PhoenixVJ — Master Projector Output"));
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
        QScreen* scr = windowHandle() ? windowHandle()->screen() : QGuiApplication::primaryScreen();
        const QRect screenGeom = scr ? scr->geometry() : QApplication::desktop()->screenGeometry(this);
        setWindowFlags(Qt::Window | Qt::FramelessWindowHint);
        setGeometry(screenGeom);
        show();
        raise();
        activateWindow();
        m_isCustomFullScreen = true;
    } else {
        setWindowFlags(Qt::Window);
        if (m_savedGeometry.isValid()) {
            setGeometry(m_savedGeometry);
        } else {
            resize(1280, 720);
        }
        show();
        raise();
        activateWindow();
        m_isCustomFullScreen = false;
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
        m_transition = static_cast<TransitionMode>(idx);
        m_pTransitionControl->setAndConfirm(static_cast<double>(idx));
        syncToolbarStates();
        update();
    });
    m_pCueTransitionControl->connectValueChangeRequest(this, [this](double v) {
        m_cueTransition = (v > 0.5);
        m_pCueTransitionControl->setAndConfirm(m_cueTransition ? 1.0 : 0.0);
        syncToolbarStates();
    });
    m_pAutoPlayControl->connectValueChangeRequest(this, [this](double v) {
        m_autoPlayEnabled = (v > 0.5);
        m_pAutoPlayControl->setAndConfirm(m_autoPlayEnabled ? 1.0 : 0.0);
        syncToolbarStates();
    });
    m_pRandomTransitionControl->connectValueChangeRequest(this, [this](double v) {
        m_randomTransition = (v > 0.5);
        m_pRandomTransitionControl->setAndConfirm(m_randomTransition ? 1.0 : 0.0);
        syncToolbarStates();
    });
    m_pRandomSweepControl->connectValueChangeRequest(this, [this](double v) {
        m_randomSweepTransition = (v > 0.5);
        m_pRandomSweepControl->setAndConfirm(m_randomSweepTransition ? 1.0 : 0.0);
        syncToolbarStates();
    });
    m_pBeatSyncControl->connectValueChangeRequest(this, [this](double v) {
        m_beatSyncEnabled = (v > 0.5);
        m_pBeatSyncControl->setAndConfirm(m_beatSyncEnabled ? 1.0 : 0.0);
        syncToolbarStates();
    });
    m_pCameraSourceControl->connectValueChangeRequest(this, [this](double v) {
        int src = static_cast<int>(v);
        m_pCameraSourceControl->setAndConfirm(static_cast<double>(src));
        if (src == m_cameraSource) {
            return;
        }
        if (src <= 0) {
            stopCameraDevice();
        } else if (src == 1 || src == 2) {
            startUsbCamera(src - 1);
        } else if (src == 3) {
void MasterVideoWidget::updateToolbarGeometry() {
    const QRect canvas = compute16x9Canvas(rect());
    const int margin = 4;

    const int leftSpace = canvas.left() - (margin * 2);
    const int rightSpace = (width() - canvas.right() - 1) - (margin * 2);
    const bool hasPillarBoxSpace = (leftSpace >= 52 && rightSpace >= 52);

    const int leftBarW = hasPillarBoxSpace ? qBound(52, leftSpace, 120) : 72;
    const int rightBarW = hasPillarBoxSpace ? qBound(52, rightSpace, 120) : 72;
    const int barHeight = qMax(130, height() - (margin * 2));

    const bool visible = hasPillarBoxSpace || m_toolbarPinned || underMouse();

    if (m_pLeftToolbar) {
        m_pLeftToolbar->setGeometry(margin, margin, leftBarW, barHeight);
        m_pLeftToolbar->setVisible(visible);
    }
    if (m_pRightToolbar) {
        m_pRightToolbar->setGeometry(
                qMax(margin, width() - rightBarW - margin),
                margin,
                rightBarW,
                barHeight);
        m_pRightToolbar->setVisible(visible);
    }
}

void MasterVideoWidget::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    updateToolbarGeometry();
}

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
        const QRect canvas = compute16x9Canvas(rect());
        const int leftSpace = canvas.left() - 8;
        const int rightSpace = (width() - canvas.right() - 1) - 8;
        const bool hasPillarBoxSpace = (leftSpace >= 52 && rightSpace >= 52);
        if (!hasPillarBoxSpace) {
            if (m_pLeftToolbar) m_pLeftToolbar->hide();
            if (m_pRightToolbar) m_pRightToolbar->hide();
        }
    }
}

void MasterVideoWidget::openOverlayManagerDialog() {
    if (m_otaOverlay.profiles.isEmpty()) {
        initDefaultSocialProfiles();
    }

    QDialog dlg(this);
    dlg.setWindowTitle(tr("PhoenixVJ — Unified Overlay, Text & Watermark Manager"));
    dlg.setMinimumWidth(490);

    auto* mainLayout = new QVBoxLayout(&dlg);
    auto* tabs = new QTabWidget(&dlg);

    // ========================================================================
    // TAB 1: OTA Social & Watermark
    // ========================================================================
    auto* otaTab = new QWidget(tabs);
    auto* otaLayout = new QVBoxLayout(otaTab);

    auto* socialGroup = new QGroupBox(tr("Social Lower-Third"), otaTab);
    auto* socialForm = new QFormLayout(socialGroup);

    auto* visibleCheck = new QCheckBox(tr("Show Social Lower-Third"), socialGroup);
    visibleCheck->setChecked(m_otaOverlay.socialVisible);
    socialForm->addRow(visibleCheck);

    auto* promoLoopCheck = new QCheckBox(tr("Auto-Cycle All Profiles (Promo Loop)"), socialGroup);
    promoLoopCheck->setChecked(m_otaOverlay.promoLoopActive);
    socialForm->addRow(promoLoopCheck);

    auto* profileCombo = new QComboBox(socialGroup);
    for (const auto& prof : m_otaOverlay.profiles) {
        profileCombo->addItem(prof.displayName);
    }
    const int initialIdx = qBound(0, m_otaOverlay.activeSocialIndex, m_otaOverlay.profiles.size() - 1);
    profileCombo->setCurrentIndex(initialIdx);
    socialForm->addRow(tr("Platform:"), profileCombo);

    auto* handleEdit = new QLineEdit(socialGroup);
    auto* subtitleEdit = new QLineEdit(socialGroup);
    auto* colorBtn = new QPushButton(tr("Pick Brand Color"), socialGroup);
    QColor currentBrandColor = m_otaOverlay.profiles[initialIdx].brandColor;

    auto updateColorButtonStyle = [&](const QColor& c) {
        colorBtn->setStyleSheet(
                QStringLiteral("background-color: %1; color: %2; font-weight: bold; padding: 4px 8px;")
                        .arg(c.name(), c.lightness() > 128 ? QStringLiteral("#000000") : QStringLiteral("#ffffff")));
    };

    auto loadProfileFields = [&](int idx) {
        if (idx < 0 || idx >= m_otaOverlay.profiles.size()) return;
        handleEdit->setText(m_otaOverlay.profiles[idx].handle);
        subtitleEdit->setText(m_otaOverlay.profiles[idx].subtitle);
        currentBrandColor = m_otaOverlay.profiles[idx].brandColor;
        updateColorButtonStyle(currentBrandColor);
    };

    int trackedIdx = initialIdx;
    auto saveCurrentProfileFields = [&]() {
        if (trackedIdx >= 0 && trackedIdx < m_otaOverlay.profiles.size()) {
            m_otaOverlay.profiles[trackedIdx].handle = handleEdit->text().trimmed();
            m_otaOverlay.profiles[trackedIdx].subtitle = subtitleEdit->text().trimmed();
            m_otaOverlay.profiles[trackedIdx].brandColor = currentBrandColor;
        }
    };

    loadProfileFields(initialIdx);

    connect(profileCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), &dlg, [&](int newIdx) {
        saveCurrentProfileFields();
        trackedIdx = newIdx;
        loadProfileFields(newIdx);
    });

    connect(colorBtn, &QPushButton::clicked, &dlg, [&]() {
        const QColor chosen = QColorDialog::getColor(currentBrandColor, &dlg, tr("Select Platform Color"));
        if (chosen.isValid()) {
            currentBrandColor = chosen;
            updateColorButtonStyle(currentBrandColor);
        }
    });

    socialForm->addRow(tr("Handle / URL:"), handleEdit);
    socialForm->addRow(tr("Subtitle:"), subtitleEdit);
    socialForm->addRow(tr("Accent Color:"), colorBtn);

    auto* animRow = new QHBoxLayout();
    auto* animCombo = new QComboBox(socialGroup);
    animCombo->addItem(tr("Slide Left"), static_cast<int>(OverlayAnim::SlideLeft));
    animCombo->addItem(tr("Slide Up"), static_cast<int>(OverlayAnim::SlideUp));
    animCombo->addItem(tr("Fade"), static_cast<int>(OverlayAnim::Fade));
    animCombo->addItem(tr("RGB Pulse"), static_cast<int>(OverlayAnim::RgbPulse));
    animCombo->addItem(tr("Random Each Trigger"), static_cast<int>(OverlayAnim::RandomEachTrigger));
    animCombo->addItem(tr("Beat Sync (1 Beat)"), static_cast<int>(OverlayAnim::BeatSync1));
    animCombo->addItem(tr("Beat Sync (4 Beats)"), static_cast<int>(OverlayAnim::BeatSync4));
    const int animIdx = animCombo->findData(static_cast<int>(m_otaOverlay.animMode));
    if (animIdx >= 0) animCombo->setCurrentIndex(animIdx);

    auto* speedSpin = new QSpinBox(socialGroup);
    speedSpin->setRange(2, 120);
    speedSpin->setSuffix(tr(" sec"));
    speedSpin->setToolTip(tr("Promo Loop Cycle Interval (seconds)"));
    speedSpin->setValue(qBound(2, m_otaOverlay.cycleIntervalSec, 120));

    animRow->addWidget(animCombo, 2);
    animRow->addWidget(speedSpin, 1);
    socialForm->addRow(tr("Behavior & Timer:"), animRow);

    auto* randomColorCheck = new QCheckBox(tr("Randomize Vibrant Color on Trigger"), socialGroup);
    randomColorCheck->setChecked(m_otaOverlay.randomColorMode);
    socialForm->addRow(randomColorCheck);

    auto* fontCombo = new QFontComboBox(socialGroup);
    fontCombo->setCurrentFont(QFont(m_otaOverlay.fontFamily));
    socialForm->addRow(tr("Font Family:"), fontCombo);

    auto* fontSizeSpin = new QSpinBox(socialGroup);
    fontSizeSpin->setRange(12, 96);
    fontSizeSpin->setValue(m_otaOverlay.fontSize);
    socialForm->addRow(tr("Font Size:"), fontSizeSpin);

    auto* socialScaleSpin = new QDoubleSpinBox(socialGroup);
    socialScaleSpin->setRange(0.4, 3.0);
    socialScaleSpin->setSingleStep(0.1);
    socialScaleSpin->setValue(static_cast<double>(m_otaOverlay.socialScale));
    socialForm->addRow(tr("Social Scale:"), socialScaleSpin);

    auto* triggerNowBtn = new QPushButton(tr("Trigger Animation Now"), socialGroup);
    socialForm->addRow(triggerNowBtn);
    otaLayout->addWidget(socialGroup);

    auto* logoGroup = new QGroupBox(tr("Corner Logo / Watermark"), otaTab);
    auto* logoForm = new QFormLayout(logoGroup);

    auto* logoVisibleCheck = new QCheckBox(tr("Show Watermark Logo"), logoGroup);
    logoVisibleCheck->setChecked(m_otaOverlay.logoVisible);
    logoForm->addRow(logoVisibleCheck);

    auto* logoPathLayout = new QHBoxLayout();
    auto* logoPathEdit = new QLineEdit(m_otaOverlay.logoPath, logoGroup);
    logoPathEdit->setReadOnly(true);
    auto* browseLogoBtn = new QPushButton(tr("Browse..."), logoGroup);
    auto* clearLogoBtn = new QPushButton(tr("Clear"), logoGroup);
    logoPathLayout->addWidget(logoPathEdit);
    logoPathLayout->addWidget(browseLogoBtn);
    logoPathLayout->addWidget(clearLogoBtn);
    logoForm->addRow(tr("Image File:"), logoPathLayout);

    auto* logoScaleSpin = new QDoubleSpinBox(logoGroup);
    logoScaleSpin->setRange(0.2, 4.0);
    logoScaleSpin->setSingleStep(0.1);
    logoScaleSpin->setValue(static_cast<double>(m_otaOverlay.logoScale));
    logoForm->addRow(tr("Logo Scale:"), logoScaleSpin);

    connect(browseLogoBtn, &QPushButton::clicked, &dlg, [&]() {
        const QString file = QFileDialog::getOpenFileName(
                &dlg, tr("Select Watermark Image"), m_otaOverlay.logoPath,
                tr("Images (*.png *.jpg *.jpeg *.webp *.svg)"));
        if (!file.isEmpty()) {
            QImage loaded(file);
            if (!loaded.isNull()) {
                logoPathEdit->setText(file);
                m_otaOverlay.logoPath = file;
                m_otaOverlay.logoImage = loaded;
                logoVisibleCheck->setChecked(true);
            }
        }
    });

    connect(clearLogoBtn, &QPushButton::clicked, &dlg, [&]() {
        logoPathEdit->clear();
        m_otaOverlay.logoPath.clear();
        m_otaOverlay.logoImage = QImage();
        logoVisibleCheck->setChecked(false);
    });

    otaLayout->addWidget(logoGroup);
    tabs->addTab(otaTab, tr("OTA Social & Logo"));

    // ========================================================================
    // TAB 2: Main Lower-Third (L3RD)
    // ========================================================================
    // TAB 2: Main Lower-Third (L3RD)
    // ========================================================================
    auto* l3Tab = new QWidget(tabs);
    auto* l3Form = new QFormLayout(l3Tab);

    auto* l3EnableCheck = new QCheckBox(tr("Enable Lower-Third Banner"), l3Tab);
    l3EnableCheck->setChecked(m_lowerThirdEnabled);
    l3Form->addRow(l3EnableCheck);

    auto* l3TitleEdit = new QLineEdit(m_lowerThirdTitle, l3Tab);
    l3Form->addRow(tr("Headline:"), l3TitleEdit);

    auto* l3SubEdit = new QLineEdit(m_lowerThirdSubtitle, l3Tab);
    l3Form->addRow(tr("Subtitle:"), l3SubEdit);

    auto* l3StyleCombo = new QComboBox(l3Tab);
    l3StyleCombo->addItems({tr("Gradient Bar"), tr("Rounded Pill"), tr("Minimal Accent"), tr("Neon RGB Frame")});
    l3StyleCombo->setCurrentIndex(qBound(0, m_lowerThirdStyle, 3));
    l3Form->addRow(tr("Banner Style:"), l3StyleCombo);

    auto* l3FontCombo = new QFontComboBox(l3Tab);
    l3FontCombo->setCurrentFont(QFont(m_lowerThirdFontFamily));
    l3Form->addRow(tr("Font Family:"), l3FontCombo);

    auto* l3ScaleSpin = new QDoubleSpinBox(l3Tab);
    l3ScaleSpin->setRange(0.4, 2.5);
    l3ScaleSpin->setSingleStep(0.1);
    l3ScaleSpin->setValue(m_lowerThirdScale);
    l3Form->addRow(tr("Scale:"), l3ScaleSpin);

    QColor l3Color = m_lowerThirdAccentColor;
    auto* l3ColorBtn = new QPushButton(tr("Pick Accent Color"), l3Tab);
    l3ColorBtn->setStyleSheet(QStringLiteral("background-color: %1; color: #ffffff; font-weight: bold;").arg(l3Color.name()));
    connect(l3ColorBtn, &QPushButton::clicked, &dlg, [&]() {
        QColor c = QColorDialog::getColor(l3Color, &dlg, tr("Lower-Third Accent Color"));
        if (c.isValid()) {
            l3Color = c;
            l3ColorBtn->setStyleSheet(QStringLiteral("background-color: %1; color: #ffffff; font-weight: bold;").arg(l3Color.name()));
        }
    });
    l3Form->addRow(tr("Accent Color:"), l3ColorBtn);
    tabs->addTab(l3Tab, tr("Lower-Third (L3RD)"));

    // ========================================================================
    // TAB 3: Frame Overlay (OVL) & RGB Splash
    // ========================================================================
    auto* ovlTab = new QWidget(tabs);
    auto* ovlForm = new QFormLayout(ovlTab);

    auto* ovlEnableCheck = new QCheckBox(tr("Enable Overlay Layer (OVL)"), ovlTab);
    ovlEnableCheck->setChecked(m_overlayEnabled);
    ovlForm->addRow(ovlEnableCheck);

    auto* ovlStyleCombo = new QComboBox(ovlTab);
    ovlStyleCombo->addItems({tr("Pulsing RGB Border"), tr("CRT Scanlines"), tr("Floating Custom Text")});
    ovlStyleCombo->setCurrentIndex(qBound(0, m_overlayStyle, 2));
    ovlForm->addRow(tr("Overlay Mode:"), ovlStyleCombo);

    auto* ovlTextEdit = new QLineEdit(m_overlayText, ovlTab);
    ovlForm->addRow(tr("Overlay Text:"), ovlTextEdit);

    auto* ovlFontCombo = new QFontComboBox(ovlTab);
    ovlFontCombo->setCurrentFont(QFont(m_overlayFontFamily));
    ovlForm->addRow(tr("Overlay Font:"), ovlFontCombo);

    auto* ovlScaleSpin = new QDoubleSpinBox(ovlTab);
    ovlScaleSpin->setRange(0.4, 3.0);
    ovlScaleSpin->setSingleStep(0.1);
    ovlScaleSpin->setValue(m_overlayScale);
    ovlForm->addRow(tr("Overlay Scale:"), ovlScaleSpin);

    auto* splashEnableCheck = new QCheckBox(tr("Enable Full-Screen RGB LED Splash"), ovlTab);
    splashEnableCheck->setChecked(m_rgbSplashEnabled);
    ovlForm->addRow(splashEnableCheck);

    auto* splashTextEdit = new QLineEdit(m_rgbSplashText, ovlTab);
    ovlForm->addRow(tr("Splash Message:"), splashTextEdit);

    auto* splashFontCombo = new QFontComboBox(ovlTab);
    splashFontCombo->setCurrentFont(QFont(m_rgbSplashFontFamily));
    ovlForm->addRow(tr("Splash Font:"), splashFontCombo);

    tabs->addTab(ovlTab, tr("Border & Text Overlays"));
    mainLayout->addWidget(tabs);

    auto applySettings = [&](bool forceTrigger) {
        saveCurrentProfileFields();

        m_otaOverlay.activeSocialIndex = profileCombo->currentIndex();
        m_otaOverlay.socialVisible = visibleCheck->isChecked();
        m_otaOverlay.promoLoopActive = promoLoopCheck->isChecked();
        m_otaOverlay.animMode = static_cast<OverlayAnim>(animCombo->currentData().toInt());
        m_otaOverlay.cycleIntervalSec = speedSpin->value();
        m_otaOverlay.randomColorMode = randomColorCheck->isChecked();
        m_otaOverlay.fontFamily = fontCombo->currentFont().family();
        m_otaOverlay.fontSize = fontSizeSpin->value();
        m_otaOverlay.socialScale = static_cast<float>(socialScaleSpin->value());

        m_otaOverlay.logoVisible = logoVisibleCheck->isChecked() && !m_otaOverlay.logoImage.isNull();
        m_otaOverlay.logoScale = static_cast<float>(logoScaleSpin->value());

        m_lowerThirdEnabled = l3EnableCheck->isChecked();
        m_lowerThirdTitle = l3TitleEdit->text().trimmed();
        m_lowerThirdSubtitle = l3SubEdit->text().trimmed();
        m_lowerThirdStyle = l3StyleCombo->currentIndex();
        m_lowerThirdFontFamily = l3FontCombo->currentFont().family();
        m_lowerThirdScale = l3ScaleSpin->value();
        m_lowerThirdAccentColor = l3Color;
        if (m_pLowerThirdControl) m_pLowerThirdControl->set(m_lowerThirdEnabled ? 1.0 : 0.0);

        m_overlayEnabled = ovlEnableCheck->isChecked();
        m_overlayStyle = ovlStyleCombo->currentIndex();
        m_overlayText = ovlTextEdit->text().trimmed();
        m_overlayFontFamily = ovlFontCombo->currentFont().family();
        m_overlayScale = ovlScaleSpin->value();
        if (m_pOverlayControl) m_pOverlayControl->set(m_overlayEnabled ? 1.0 : 0.0);

        m_rgbSplashEnabled = splashEnableCheck->isChecked();
        m_rgbSplashText = splashTextEdit->text().trimmed();
        m_rgbSplashFontFamily = splashFontCombo->currentFont().family();
        if (m_pRgbSplashControl) m_pRgbSplashControl->set(m_rgbSplashEnabled ? 1.0 : 0.0);

        if (m_pPromoLoopTimer) {
            m_pPromoLoopTimer->setInterval(qMax(2, m_otaOverlay.cycleIntervalSec) * 1000);
            if (m_otaOverlay.promoLoopActive) {
                if (!m_pPromoLoopTimer->isActive()) {
                    m_pPromoLoopTimer->start();
                }
            } else {
                m_pPromoLoopTimer->stop();
            }
        }

        if (forceTrigger || m_otaOverlay.socialVisible) {
            triggerSocialOverlay(m_otaOverlay.activeSocialIndex);
        }

        saveOverlaySettings();
        syncToolbarStates();
        update();
        if (m_pProjectorWindow && m_pProjectorWindow->isVisible()) {
            m_pProjectorWindow->update();
        }
    };

    connect(triggerNowBtn, &QPushButton::clicked, &dlg, [&]() {
        visibleCheck->setChecked(true);
        applySettings(true);
    });

    auto* buttonBox = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(buttonBox, &QDialogButtonBox::accepted, &dlg, [&]() {
        applySettings(false);
        dlg.accept();
    });
    connect(buttonBox, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    mainLayout->addWidget(buttonBox);

    dlg.exec();
}

void MasterVideoWidget::editLowerThirdText() {
    openOverlayManagerDialog();
}

void MasterVideoWidget::editSplashText() {
    openOverlayManagerDialog();
}

void MasterVideoWidget::triggerAutoTransition() {
    if (!m_pCrossfader) {
        return;
    }
    if (m_randomTransition) {
        int randMode = QRandomGenerator::global()->bounded(8);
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
        m_pTransitionControl->setAndConfirm(static_cast<double>(mode));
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

    QAction* editSocialAct = menu.addAction(QStringLiteral("Unified Overlay, Text & Watermark Manager..."));
    connect(editSocialAct, &QAction::triggered, this, &MasterVideoWidget::openOverlayManagerDialog);

    QAction* cycleOverlayAct = menu.addAction(QStringLiteral("Cycle Overlay Style (Neon / Scanlines / Text)"));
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
