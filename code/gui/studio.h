#pragma once
#include <QtWidgets>
#include <QLocalServer>
#include <QLocalSocket>
#include <functional>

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
protected:
    void paintEvent(QPaintEvent *) override;
};

// Only finite commands use one-shot processes. Video and serial keep their own
// long-running worker, lock and clean shutdown path, shared with the CLI.
class Studio : public QWidget {
public:
    explicit Studio(const QString &path);
    ~Studio() override;
    void requestClose();
private:
    QString ipc, root;
    Viewer *view=nullptr;
    QPushButton *previewBtn, *recordBtn, *photoBtn, *settingsBtn, *armBtn, *checkBtn;
    QLabel *sensor, *disk, *notice, *portState, *cameraState, *clockLabel;
    QComboBox *port, *stream, *interval, *step;
    QSpinBox *seconds;
    QCheckBox *web;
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
    void pulse(QString command);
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
