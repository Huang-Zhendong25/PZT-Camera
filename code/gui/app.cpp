#include "studio.h"
#include <csignal>
#include <sys/stat.h>
#include <sys/resource.h>

static volatile sig_atomic_t quitting=0;
static void quitSoon(int) { quitting=1; }

int main(int argc,char **argv)
{
    umask(0077);
    struct rlimit limit={0,0};
    setrlimit(RLIMIT_CORE,&limit);
    if(argc>1){
        printf("在 EC-I3588J 的图形会话中运行 ./ipc_gui 。终端控制保留 ./ipc --help 。\n");
        return 0;
    }
    // Remote SSH shells normally lack DISPLAY. Prefer the local HDMI session then.
    if(qEnvironmentVariableIsEmpty("DISPLAY") && qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY")
       && qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")){
        if(!QFileInfo::exists("/tmp/.X11-unix/X0")){
            fprintf(stderr,"主机图形会话不可用，请先登录图形桌面，或通过 ./ipc 使用命令行。\n");
            return 1;
        }
        qputenv("DISPLAY",":0");
    }
    QApplication app(argc,argv);
    skin(app);
    QString ipc=app.applicationDirPath()+"/ipc";
    if (!QFileInfo(ipc).isExecutable()) {
        QMessageBox::critical(nullptr,"无法启动","未找到 ipc。请在 code 目录执行 make studio。");
        return 1;
    }
    Studio ui(ipc);
    for(int s:{SIGINT,SIGTERM,SIGHUP}) std::signal(s,quitSoon);
    QTimer signalsTimer;
    QObject::connect(&signalsTimer,&QTimer::timeout,&ui,[&]{
        if(quitting){signalsTimer.stop();ui.requestClose();}
    });
    signalsTimer.start(180);
    ui.showMaximized();
    return app.exec();
}
