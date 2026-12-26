#pragma once
#include <QtWidgets>
#include <QLocalServer>
#include <QLocalSocket>
#include <functional>
#include "focus_search.h"
#include "focus_gate.h"

void skin(QApplication &app);
QIcon glyph(QString name, QColor color = QColor("#405269"));
QPushButton *button(const QString &id, const QString &text, const QString &icon = {}, const QString &role = {});
QLabel *textLabel(const QString &text, const QString &role = {});

class Viewer : public QWidget {
public:
    Viewer();
    QImage frame;
    QString hint, state, decoder, duration;
    bool live=false, writing=false;
    QRect imageRect() const;
    QRect focusArea;
    QImage detail;
    QString detailText;
    std::function<void(QPointF)> pick;
protected:
    void paintEvent(QPaintEvent *) override;
    void mousePressEvent(QMouseEvent *) override;
};

// Only finite commands use one-shot processes. Video and serial keep their own
// long-running worker, lock and clean shutdown path, shared with the CLI.
class Studio : public QWidget {
public:
    explicit Studio(const QString &path, QString interfaceName="eth1");
    ~Studio() override;
    void requestClose();
private:
    QString ipc, root, cameraInterface;
    Viewer *view=nullptr;
    QPushButton *previewBtn, *recordBtn, *photoBtn, *settingsBtn, *armBtn, *checkBtn;
    QLabel *sensor, *disk, *notice, *portState, *cameraState, *clockLabel;
    QComboBox *port, *stream, *interval;
    QSpinBox *seconds;
    QCheckBox *web, *autoFocus;
    QLabel *lensHint;
    QPushButton *heldButton=nullptr;
    QProcess lens;
    QTimer lensBeat, stepEnd, focusGuard;
    QByteArray lensReply;
    QString lensCommand;
    bool held=false, followFocus=false, probing=false;
    QPointer<QProcess> focusReader, focusStream;
    FocusGate focusGate;
    QPointer<QPushButton> pendingLens;
    QString pendingCommand, pendingDrops;
    QImage watchReference;
    QElapsedTimer watchTimer;
    struct FocusReference {
        QImage scene;
        QSize size;
        QPoint target;
        bool stream=false;
        double score=0, detail=0;
    } focused;
    int lastDirection=0, manualDirection=0;
    bool zoomPending=false, panPending=false, panAfterStop=false;
    int sceneChanges=0;
    QTimer hideDetail;
    struct Focus {
        bool active=false;
        QSize previewSize;
        QByteArray buffer;
        QElapsedTimer streamAge;
        bool usingStream=false, automatic=false, zoom=false, pan=false;
        int samples=0;
        FocusSearch::Result verify=FocusSearch::More;
        double prev=0, prior=0;
        qint64 lastStamp=0;
        QPoint target;
        QImage scene;
        QString drops;
        FocusSearch search;
        QElapsedTimer settle, total, request;
    } af;
    QVector<QPushButton*> lensButtons;
    QWidget *pad;
    QHash<char,QPushButton*> arrows;
    QStringList activity;
    QProcess media, motor;
    QTimer heartbeat;
    char direction=0;
    bool armed=false, keyHeld=false, checking=false, movingLens=false, closing=false;
    int jobs=0;
    enum Mode {Idle, Preview, Record};
    Mode mode=Idle, follow=Idle;
    bool stopping=false, resume=false;
    QLocalServer server;
    QPointer<QLocalSocket> channel;
    QElapsedTimer lastFrame, recording, lastSpace;
    QByteArray packet, logs, motorBuffer;
    bool received=false;
    unsigned int session=0;
    using Done=std::function<void(bool,const QString&)>;
    void build();
    QWidget *makeControls();
    QWidget *makeCapture();
    QWidget *makeTop();
    void report(QString msg,bool error=false);
    void run(const QStringList &args, Done done);
    void pollDevices(bool manual=false);
    void updateClock();
    void showLibrary();
    void showActivity();
    void setupLens();
    void startLens(const QString &, QPushButton *source=nullptr);
    void endHold(bool allowAuto=false);
    void cancelLens();
    void lensEnded(bool ok);
    void stopLens();
    void setLensBusy(bool);
    void startFocus(QPointF target,bool automatic=false);
    void focusFrame();
    void requestFocus(bool zoom=false,bool pan=false);
    void watchScene();
    void startFocusStream();
    void readFocusStream();
    void endFocusStream();
    void streamUnavailable();
    void readFocusStill();
    void evaluateFocus(const QImage &);
    bool focusSafe();
    void finishFocus(QString status={}, bool error=false);
    void showHelp();
    void connectMotor();
    void press(char d,bool keyboard=false);
    void release(char d=0);
    void disarm();
    void motorEnded();
    void setupMedia();
    void startMedia(Mode next);
    void stopMedia(Mode next=Idle);
    void mediaEnded(bool ok);
    void processLines(bool finish=false);
    void readFrames();
    void updateMedia();
    void shutdownCheck();
    bool eventFilter(QObject *,QEvent *) override;
    void closeEvent(QCloseEvent *) override;
};
