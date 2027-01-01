#pragma once

#include <QByteArray>
#include <QColor>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QDateTime>
#include <QEvent>
#include <QFont>
#include <QImage>
#include <QList>
#include <QMouseEvent>
#include <QMutex>
#include <QMutexLocker>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QPaintEvent>
#include <QPainter>
#include <QPixmap>
#include <QPointF>
#include <QProcess>
#include <QPushButton>
#include <QQueue>
#include <QRect>
#include <QResizeEvent>
#include <QSizeF>
#include <QString>
#include <QStringList>
#include <QThread>
#include <QTimer>
#include <QWaitCondition>
#include <QWidget>
#include <QtMultimedia/QCamera>
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
#include <QtMultimedia/QCameraImageCapture>
#endif

#include "control/controlobject.h"
#include "control/controlproxy.h"

struct AVFormatContext;
struct AVCodecContext;
struct AVStream;
struct AVFrame;
struct SwsContext;

class MasterVideoWidget;

// --- OTA Social & Overlay Data Structures ---
enum class OverlayAnim {
    SlideLeft = 0,
    SlideUp = 1,
    Fade = 2,
    RgbPulse = 3,
    RandomEachTrigger = 4,
    BeatSync1 = 5,
    BeatSync4 = 6
};

struct SocialProfile {
    QString id;
    QString displayName;
    QString badgeCode;
    QString handle;
    QString subtitle;
    QColor brandColor;
};

struct OverlayState {
    QList<SocialProfile> profiles;
    int activeSocialIndex = 0;
    bool socialVisible = false;
    bool promoLoopActive = false;
    OverlayAnim animMode = OverlayAnim::SlideLeft;
    OverlayAnim latchedAnim = OverlayAnim::SlideLeft;
    int cycleIntervalSec = 12;
    bool randomColorMode = false;
    bool multiColorBlendMode = true;
    QColor currentDynamicColor = QColor(232, 93, 4);
    QColor blendColorA = QColor(232, 93, 4);
    QColor blendColorB = QColor(131, 56, 236);
    QColor blendColorC = QColor(0, 210, 255);
    qint64 animStartMs = 0;
    QString fontFamily = QStringLiteral("Arial");
    int fontSize = 24;
    float socialScale = 1.0f;
    QPointF socialPos = QPointF(0.05, 0.78);

    QString logoPath;
    QImage logoImage;
    bool logoVisible = false;
    float logoScale = 1.0f;
    QPointF logoPos = QPointF(0.84, 0.05);
};

// --- Background MP4 Recording Worker (Zero GUI Lag + 1x Wall-Clock PTS + Audio) ---
class NativeVideoRecorderWorker : public QThread {
    Q_OBJECT
  public:
    explicit NativeVideoRecorderWorker(QObject* parent = nullptr);
    ~NativeVideoRecorderWorker() override;

    bool startRecording(const QString& outputPath, int width, int height, int audioBitrateKbps, int sampleRate = 44100);
    void enqueueVideoFrame(const QImage& frame, qint64 ptsMs);
    void enqueueAudioSamples(const float* interleavedStereo, int numFrames, int sampleRate);
    void stopRecording();
    bool isRecording() const;

  protected:
    void run() override;

  private:
    struct QueuedVideoFrame {
        QImage image;
        qint64 ptsMs{0};
    };

    struct QueuedAudioChunk {
        QByteArray pcmFloat;
        int numFrames{0};
        int sampleRate{44100};
    };

    void cleanupLibav();
    void encodeVideoFrameInternal(const QueuedVideoFrame& item);
    void encodeAudioChunkInternal(const QueuedAudioChunk& chunk);

    mutable QMutex m_queueMutex;
    QWaitCondition m_queueCond;
    QQueue<QueuedVideoFrame> m_videoQueue;
    QQueue<QueuedAudioChunk> m_audioQueue;
    bool m_running{false};
    bool m_stopRequested{false};

    AVFormatContext* m_pFmtCtx{nullptr};
    AVCodecContext* m_pVideoCodecCtx{nullptr};
    AVStream* m_pVideoStream{nullptr};
    AVFrame* m_pYuvFrame{nullptr};
    SwsContext* m_pSwsCtx{nullptr};
    int64_t m_lastVideoPtsMs{-1};

    AVCodecContext* m_pAudioCodecCtx{nullptr};
    AVStream* m_pAudioStream{nullptr};
    AVFrame* m_pAudioFrame{nullptr};
    QByteArray m_audioAccumulator;
    int64_t m_audioSamplesWritten{0};
    int m_targetSampleRate{44100};
};

class ProjectorWindow : public QWidget {
    Q_OBJECT
  public:
    explicit ProjectorWindow(MasterVideoWidget* pMaster, QWidget* parent = nullptr);

  public slots:
    void toggleFullScreen();

  protected:
    void paintEvent(QPaintEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void closeEvent(QCloseEvent* event) override;

  signals:
    void windowClosed();

  private:
    MasterVideoWidget* m_pMaster{nullptr};
    bool m_isCustomFullScreen{false};
    QRect m_savedGeometry;
};

class MasterVideoWidget : public QWidget {
    Q_OBJECT
  public:
    enum class TransitionMode {
        Mix = 0,
        WipeHorizontal = 1,
        WipeVertical = 2,
        Cut = 3,
        Zoom = 4,
        LumaFade = 5,
        SlidePush = 6,
        RgbGlitch = 7
    };
    Q_ENUM(TransitionMode)

    explicit MasterVideoWidget(QWidget* parent = nullptr);
    ~MasterVideoWidget() override;

    // Static audio tap called from Mixxx EngineMaster audio callback
    static void pushMasterAudioSamples(const float* interleavedStereo, int numFrames, int sampleRate);

    void renderComposite(QPainter& painter, const QRect& targetRect, bool isProjectorOutput = false);

  public slots:
    void toggleProjectorWindow();
    void setTransitionMode(TransitionMode mode);
    void triggerAutoTransition();
    void editSplashText();
    void editLowerThirdText();
    void startUsbCamera(int deviceIndex);
    void startWifiCamera(const QString& streamUrl, bool tryAltPath = false);
    void stopCameraDevice();
    void openOverlayManagerDialog();
    void openCountdownSetupDialog();

  private slots:
    void onPromoLoopTimeout();

  protected:
    void enterEvent(QEvent* event) override;
    void leaveEvent(QEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void contextMenuEvent(QContextMenuEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;

  private:
    void buildQuickToolbar();
    void setupUniqueButtonContextMenus();
    void syncToolbarStates();
    void updateToolbarGeometry();
    void drawCentered(QPainter& painter, const QRect& targetRect, const QImage& img, double opacity);
    void drawDynamicBorder(QPainter& painter, const QRect& borderRect, int styleMode, double scale, bool isFullScreenWiden);
    void renderCameraLayer(QPainter& painter, const QRect& targetRect);
    void renderOverlayLayer(QPainter& painter, const QRect& bounds, const QRect& targetRect);
    void renderLowerThirdLayer(QPainter& painter, const QRect& targetRect);
    void renderRgbSplashLayer(QPainter& painter, const QRect& targetRect);
    void renderCountdownLayer(QPainter& painter, const QRect& targetRect);
    void renderRecBadge(QPainter& painter, const QRect& targetRect);

    // --- Built-in Libav MP4 Recorder ---
    bool startNativeRecording(const QString& outputPath, int width, int height);
    void writeNativeRecordingFrame(const QImage& rgbaImage);
    void writeNativeRecordingFrame(const QImage& rgbaImage, qint64 ptsMs);
    void stopNativeRecording();

    mutable QMutex m_cameraMutex;

    // --- OTA Social, Overlay & Pre-Rec Helpers ---
    void initDefaultSocialProfiles();
    void loadOverlaySettings();
    void saveOverlaySettings();
    void triggerSocialOverlay(int profileIndex);
    void drawOtaSocialOverlays(QPainter& painter, const QRect& targetRect);
    bool showPreRecSetupDialog();
    QColor generateRandomVibrantColor() const;
    void cycleOtaBlendColors();

    ControlProxy* m_pCrossfader{nullptr};
    ControlProxy* m_pVol1{nullptr};
    ControlProxy* m_pVol2{nullptr};
    ControlProxy* m_pPlay1{nullptr};
    ControlProxy* m_pPlay2{nullptr};
    ControlProxy* m_pBeatActive1{nullptr};
    ControlProxy* m_pBeatActive2{nullptr};

    ControlObject* m_pTransitionControl{nullptr};
    ControlObject* m_pUpfaderPreviewControl{nullptr};
    ControlObject* m_pCueTransitionControl{nullptr};
    ControlObject* m_pAutoPlayControl{nullptr};
    ControlObject* m_pRandomTransitionControl{nullptr};
    ControlObject* m_pRandomSweepControl{nullptr};
    ControlObject* m_pBeatSyncControl{nullptr};
    ControlObject* m_pCameraSourceControl{nullptr};
    ControlObject* m_pLowerThirdControl{nullptr};
    ControlObject* m_pOverlayControl{nullptr};
    ControlObject* m_pRgbSplashControl{nullptr};

    TransitionMode m_transition{TransitionMode::Mix};
    ProjectorWindow* m_pProjectorWindow{nullptr};

    bool m_cueTransition{false};
    bool m_autoPlayEnabled{true};
    bool m_randomTransition{false};
    bool m_randomSweepTransition{false};
    bool m_beatSyncEnabled{false};
    double m_lastCrossfaderVal{0.0};
    double m_prevXfaderNorm{0.5};
    bool m_xfaderAtEdge{true};
    bool m_wasBeatActive{false};
    int m_beatCounter{0};
    int m_beatsPerTransition{16};

    // --- Camera State (0 = Off, 1 = USB/Built-in 1, 2 = USB 2, 3 = Wi-Fi Stream) ---
    int m_cameraSource{0};
    bool m_cameraPipMode{false};
    int m_cameraBorderStyle{0}; // 0: Accent Solid, 1: Rainbow RGB, 2: Flaming Fire, 3: High Contrast Strobe
    QCamera* m_pUsbCamera{nullptr};
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
    QCameraImageCapture* m_pUsbImageCapture{nullptr};
#endif
    QTimer* m_pUsbCaptureTimer{nullptr};
    QNetworkAccessManager* m_pNetManager{nullptr};
    QNetworkReply* m_pWifiCamReply{nullptr};
    QByteArray m_mjpegBuffer;
    QString m_wifiCamUrl{QStringLiteral("http://192.168.0")};
    QString m_wifiCamError;
    bool m_wifiTriedAltPath{false};
    QImage m_latestCameraFrame;

    // --- REC State (Libav MP4 Encoder & Pre-Rec Setup) ---
    bool m_isRecording{false};
    qint64 m_recStartMs{0};
    qint64 m_lastRecCaptureMs{0};
    QProcess* m_pFfmpegProcess{nullptr};
    NativeVideoRecorderWorker* m_pRecorderWorker{nullptr};
    AVFormatContext* m_pRecFmtCtx{nullptr};
    NativeVideoRecorderWorker* m_pRecorderWorker{nullptr};
    AVFormatContext* m_pRecFmtCtx{nullptr};
    AVCodecContext* m_pRecCodecCtx{nullptr};
    AVStream* m_pRecVideoStream{nullptr};
    AVFrame* m_pRecYuvFrame{nullptr};
    SwsContext* m_pRecSwsCtx{nullptr};
    int64_t m_recFramePts{0};
    QString m_recordingOutputPath;
    QString m_recSaveDir;
    QString m_recFileName;
    int m_recWidth{1280};
    int m_recHeight{720};
    int m_recAudioBitrateKbps{192};

    // --- Lower Third State & Styling ---
    bool m_lowerThirdEnabled{false};
    int m_lowerThirdStyle{0};
    QString m_lowerThirdTitle{QStringLiteral("PHOENIX LIVE")};
    QString m_lowerThirdSubtitle{QStringLiteral("The Night Wolves Worldwide")};
    QString m_lowerThirdFontFamily{QStringLiteral("Arial Black")};
    double m_lowerThirdScale{1.0};
    QColor m_lowerThirdAccentColor{QColor(232, 93, 4)};

    // --- Overlay & Border Styling ---
    bool m_overlayEnabled{false};
    int m_overlayStyle{0}; // 0: Pulsing RGB Border, 1: CRT Scanlines, 2: Floating Text, 3: Flaming Border, 4: High Contrast Border
    bool m_overlayWidenFullScreen{true};
    QString m_overlayText{QStringLiteral("PHOENIX VJ")};
    QString m_overlayFontFamily{QStringLiteral("Arial Black")};
    double m_overlayScale{1.0};
    QColor m_overlayColor{QColor(255, 165, 0)};
    QPixmap m_overlayPixmap;

    // --- OTA Social & Logo State ---
    OverlayState m_otaOverlay;
    QTimer* m_pPromoLoopTimer{nullptr};
    int m_otaBeatCounter{0};
    bool m_otaWasBeatActive{false};
    QRect m_lastOtaSocialRect;
    QRect m_lastOtaLogoRect;

    // --- RGB LED Splash State & Color Variants ---
    bool m_rgbSplashEnabled{false};
    QString m_rgbSplashText{QStringLiteral("PHOENIX POWERED BY THE NIGHT WOLVES WORLD WIDE")};
    QString m_rgbSplashFontFamily{QStringLiteral("Arial Black")};
    double m_rgbSplashScale{1.0};
    int m_rgbPhase{0};
    int m_rgbSplashAnimMode{0};     // 0: Matrix Pulse, 1: Pop-Up Bounce, 2: Beat Strobe, 3: Marquee Scroll
    int m_rgbSplashColorVariant{0}; // 0: Rainbow RGB, 1: Flaming Fire, 2: Neon Cyan, 3: Electric Magenta, 4: Emerald Green, 5: Ice White
    qint64 m_rgbSplashTriggerMs{0};
    QPixmap m_cachedLedPixmap;
    QString m_cachedLedText;
    QSize m_cachedLedSize;
    int m_cachedLedAnimMode{-1};
    int m_cachedLedColorVariant{-1};

    // --- Event / Midnight Countdown State ---
    bool m_countdownEnabled{false};
    bool m_countdownUseClockTarget{true}; // true: Target clock time (e.g. 00:00:00 Midnight), false: Duration timer
    QDateTime m_countdownTargetDateTime;
    int m_countdownDurationSec{60};
    qint64 m_countdownStartMs{0};
    int m_countdownCelebrationSec{45};
    QString m_countdownHeaderText{QStringLiteral("COUNTDOWN TO 2027")};
    QString m_countdownFinishText{QStringLiteral("HAPPY NEW YEAR 2027!")};
    int m_countdownColorStyle{1}; // 0: Rainbow RGB, 1: Flaming Fire, 2: Gold & White VIP, 3: Neon Cyan
    double m_countdownScale{1.0};
    QPointF m_countdownPos{QPointF(0.50, 0.45)};
    QRect m_lastCountdownRect;

    // --- Normalized Positioning (0.0 = top/left, 1.0 = bottom/right) ---
    QPointF m_lowerThirdPos{QPointF(0.05, 0.80)};
    QPointF m_overlayTextPos{QPointF(0.50, 0.15)};
    QPointF m_cameraPipPos{QPointF(0.72, 0.05)};
    QSizeF m_cameraPipSize{QSizeF(0.25, 0.25)};

    QRect m_lastLowerThirdRect;
    QRect m_lastOverlayTextRect;
    QRect m_lastCameraPipRect;

    enum class DragTarget { None, LowerThird, OverlayText, CameraPip, OtaSocial, OtaLogo, Countdown };
    DragTarget m_dragTarget{DragTarget::None};
    QPointF m_dragOffset;

    // --- Auto-Fade Animation State ---
    bool m_toolbarPinned{false};
    bool m_autoFadeActive{false};
    double m_autoFadeStart{0.0};
    double m_autoFadeTarget{0.0};
    double m_autoFadeProgress{0.0};
    int m_fadeDurationMs{1000};

    // --- Quick-Access Pillar-Box Toolbars ---
    QWidget* m_pLeftToolbar{nullptr};
    QWidget* m_pRightToolbar{nullptr};
    QPushButton* m_pBtnTransitionDropdown{nullptr};
    QPushButton* m_pBtnFadeNow{nullptr};
    QPushButton* m_pBtnRandomTrans{nullptr};
    QPushButton* m_pBtnProjector{nullptr};
    QPushButton* m_pBtnRec{nullptr};
    QPushButton* m_pBtnCamDropdown{nullptr};
    QPushButton* m_pBtnLowerThird{nullptr};
    QPushButton* m_pBtnOverlay{nullptr};
    QPushButton* m_pBtnRgbSplash{nullptr};
    QPushButton* m_pBtnOtaSocial{nullptr};
    QPushButton* m_pBtnCountdown{nullptr};
};
