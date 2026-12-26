#include "studio.h"
#include "settings_dialog.h"

namespace {
QFrame *box(QString id="card"){
    auto *w=new QFrame;w->setObjectName(id);return w;
}
QFrame *rule(bool vertical=false){
    auto *r=box("rule");
    if(vertical)r->setFixedSize(1,25);else r->setFixedHeight(1);
    return r;
}
QLabel *icon(QString name,QColor c="#087c81"){
    auto *l=textLabel("");l->setPixmap(glyph(name,c).pixmap(20,20));l->setFixedSize(20,20);
    return l;
}
QHBoxLayout *section(QString symbol,QString name){
    auto *h=new QHBoxLayout;
    h->setSpacing(8);h->addWidget(icon(symbol));h->addWidget(textLabel(name,"section"));h->addStretch();
    return h;
}
QComboBox* choice(QString name,QStringList values){
    auto *c=new QComboBox;c->setObjectName(name);c->addItems(values);c->setFocusPolicy(Qt::StrongFocus);return c;
}
}

QWidget *Studio::makeTop()
{
    auto *w=box("top");
    auto *row=new QHBoxLayout(w);row->setContentsMargins(22,13,20,13);row->setSpacing(9);
    auto *brand=textLabel("");
    QPixmap logo(":/logo.png");
    auto mark=logo.scaledToWidth(364,Qt::SmoothTransformation);mark.setDevicePixelRatio(2);
    brand->setPixmap(mark);brand->setObjectName("brand");
    row->addWidget(brand);row->addWidget(rule(true));row->addWidget(textLabel("相机控制台","title"));
    row->addStretch();
    cameraState=textLabel("正在检测");cameraState->setObjectName("state");
    cameraState->setToolTip("相机模组    eth1    192.168.1.168");
    row->addWidget(cameraState);
    checkBtn=button("refresh","","refresh","tool");checkBtn->setToolTip("重新检测相机和 USB 串口");
    row->addWidget(checkBtn);row->addWidget(rule(true));
    auto *library=button("library"," 影像库","folder","tool");row->addWidget(library);
    settingsBtn=button("settings"," 设备设置","settings","tool");row->addWidget(settingsBtn);
    auto *guide=button("help"," 帮助","help","tool");
    guide->setToolTip("使用帮助    F1");
    row->addWidget(guide);
    connect(guide,&QPushButton::clicked,this,&Studio::showHelp);
    auto *helpKey=new QShortcut(QKeySequence(Qt::Key_F1),this);
    connect(helpKey,&QShortcut::activated,guide,&QPushButton::click);
    auto *screen=button("fullscreen","","screen","tool");screen->setToolTip("切换全屏    F11");
    row->addWidget(screen);
    connect(checkBtn,&QPushButton::clicked,this,[this]{pollDevices(true);});
    connect(library,&QPushButton::clicked,this,&Studio::showLibrary);
    connect(settingsBtn,&QPushButton::clicked,this,[this]{cancelLens();release();showSettings(this,ipc,mode!=Idle||movingLens);});
    connect(screen,&QPushButton::clicked,this,[this]{cancelLens();release();if(isFullScreen())showMaximized();else showFullScreen();});
    auto *key=new QShortcut(QKeySequence(Qt::Key_F11),this);
    connect(key,&QShortcut::activated,screen,&QPushButton::click);
    return w;
}

QWidget *Studio::makeCapture()
{
    auto *w=box();auto *v=new QVBoxLayout(w);
    v->setContentsMargins(16,14,16,14);v->setSpacing(12);
    auto *row=new QHBoxLayout;
    previewBtn=button("preview"," 开始预览","play","primary");
    photoBtn=button("photo"," 拍照","photo");
    recordBtn=button("record"," 开始录像","record","record");
    for(auto *b:{previewBtn,photoBtn,recordBtn}){
        b->setMinimumHeight(31);b->setIconSize({20,20});row->addWidget(b,1);
    }
    connect(previewBtn,&QPushButton::clicked,this,[this]{
        if(mode==Idle)startMedia(Preview);else if(mode==Preview)stopMedia();
    });
    connect(recordBtn,&QPushButton::clicked,this,[this]{
        if(mode==Record){stopMedia(resume?Preview:Idle);return;}
        resume=mode==Preview;
        if(resume)stopMedia(Record);else startMedia(Record);
    });
    connect(photoBtn,&QPushButton::clicked,this,[this]{
        photoBtn->setEnabled(false);report("正在保存照片…");
        run({"photo"},[this](bool ok,const QString &s){
            photoBtn->setEnabled(true);report(s.isEmpty()?(ok?"照片已保存":"拍照失败"):s,!ok);
        });
    });
    v->addLayout(row);
    auto *line=new QHBoxLayout;line->setSpacing(10);
    line->addWidget(textLabel("录像码流","muted"));
    stream=choice("stream",{"主码流","辅码流"});line->addWidget(stream);
    line->addSpacing(6);
    line->addWidget(textLabel("时长","muted"));
    seconds=new QSpinBox;seconds->setObjectName("seconds");seconds->setRange(0,604800);
    seconds->setSuffix(" 秒");seconds->setSpecialValueText("手动停止");seconds->setMinimumWidth(128);
    seconds->setToolTip("输入秒数定时录像，0 为手动停止，最长 7 天");
    seconds->setAccelerated(true);
    line->addWidget(seconds);line->addStretch();
    web=new QCheckBox("同步网页预览");web->setObjectName("web");
    web->setToolTip("启用后可转发主机的 8088 端口在 Windows 预览，需额外 JPEG 编码");
    line->addWidget(web);v->addLayout(line);return w;
}

QWidget *Studio::makeControls()
{
    auto *wrap=new QWidget;
    wrap->setMinimumWidth(298);wrap->setMaximumWidth(365);
    auto *tools=new QVBoxLayout(wrap);tools->setContentsMargins(0,0,0,0);tools->setSpacing(14);
    auto *lens=box();auto *lv=new QVBoxLayout(lens);
    lv->setContentsMargins(17,15,17,16);lv->setSpacing(11);
    auto *heading=section("lens","镜头控制");
    autoFocus=new QCheckBox("自动聚焦");autoFocus->setObjectName("autoFocus");
    autoFocus->setToolTip("画面稳定后自动对焦中心，也可点击目标。按 Esc 中止本轮，取消勾选可关闭自动调节。");
    heading->addWidget(autoFocus);lv->addLayout(heading);
    lensHint=textLabel("按住调节，松开停止","small");
    lensHint->setObjectName("lensHint");lv->addWidget(lensHint);
    lv->setSpacing(8);
    auto pair=[&](QString a,QString b,QString first,QString second){
        auto *h=new QHBoxLayout;
        for(int i:{0,1}){
            auto cmd=i?b:a;
            auto *btn=button(cmd," "+(i?second:first),cmd.startsWith("zoom")?(i?"plus":"minus"):"focus");
            btn->setMinimumHeight(24);h->addWidget(btn,1);lensButtons.append(btn);
            btn->setFocusPolicy(Qt::NoFocus);
            btn->setAutoRepeat(false);
            connect(btn,&QPushButton::pressed,this,[this,cmd,btn]{startLens(cmd,btn);});
            connect(btn,&QPushButton::released,this,[this,btn]{
                if(pendingLens==btn)pendingLens.clear();
                if(heldButton==btn)endHold(true);
            });
        }
        lv->addLayout(h);
    };
    pair("zoom-out","zoom-in","拉远","拉近");
    pair("focus-out","focus-in","聚焦 −","聚焦 +");
    auto *extra=new QHBoxLayout;
    auto *autoBtn=button("autofocus","中心对焦","focus","secondary");lensButtons.append(autoBtn);
    auto *stopLens=button("lensStop","停止镜头");
    extra->addWidget(autoBtn,1);extra->addWidget(stopLens,1);lv->addLayout(extra);
    autoBtn->setToolTip("在实时预览的中心区域执行一次对焦");
    connect(autoBtn,&QPushButton::clicked,this,[this]{startFocus({0.5,0.5});});
    connect(stopLens,&QPushButton::pressed,this,&Studio::stopLens);
    tools->addWidget(lens);
    auto *base=box("panel");auto *v=new QVBoxLayout(base);
    v->setContentsMargins(17,16,17,14);v->setSpacing(11);
    auto *head=section("pad","独立云台");
    portState=textLabel("未连接","muted");head->addWidget(portState);
    v->addLayout(head);
    auto *link=new QHBoxLayout;
    port=choice("ports",{});port->setPlaceholderText("选择 USB 串口");port->setMinimumWidth(148);
    connect(port,QOverload<int>::of(&QComboBox::currentIndexChanged),this,[this](int i){armBtn->setEnabled(i>=0);});
    port->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Fixed);
    armBtn=button("arm","连接",{},"secondary");armBtn->setEnabled(false);armBtn->setMinimumWidth(56);
    link->addWidget(port,1);link->addWidget(armBtn);
    v->addLayout(link);
    armBtn->setToolTip("连接前请确认所选端口是独立云台。打开串口后，按方向键会实际驱动云台。");
    connect(armBtn,&QPushButton::clicked,this,[this]{
        if(motor.state()==QProcess::NotRunning)connectMotor();else disarm();
    });
    auto *speedRow=new QHBoxLayout;
    speedRow->addWidget(textLabel("9600 · 8N1","muted"));speedRow->addStretch();
    speedRow->addWidget(textLabel("间隔","muted"));
    interval=choice("interval",{"30 ms","50 ms","80 ms","100 ms","150 ms","250 ms"});
    interval->setCurrentIndex(1);speedRow->addWidget(interval);v->addLayout(speedRow);
    v->addWidget(rule());v->addStretch(1);
    pad=new QWidget;auto *d=new QGridLayout(pad);d->setContentsMargins(0,0,0,0);d->setSpacing(6);
    for(char k:QByteArray("ULRDS")){
        auto *b=button(QString("dir%1").arg(QChar(k)),"",k=='S'?"stop":QString(QChar(k)),k=='S'?"stop":"dir");
        b->setFixedSize(62,44);b->setIconSize({24,24});b->setFocusPolicy(Qt::NoFocus);
        arrows[k]=b;
        d->addWidget(b,k=='U'?0:k=='D'?2:1,k=='L'?0:k=='R'?2:1);
        if(k=='S'){
            connect(b,&QPushButton::pressed,this,[this]{release();});
            b->setToolTip("停止云台运动");
        }else{
            connect(b,&QPushButton::pressed,this,[this,k]{press(k);});
            connect(b,&QPushButton::released,this,[this,k]{release(k);});
        }
    }
    pad->setEnabled(false);v->addWidget(pad,0,Qt::AlignCenter);v->addStretch(1);
    v->addWidget(textLabel("按住方向键移动，松开停止","small"),0,Qt::AlignCenter);
    tools->addWidget(base,1);
    return wrap;
}

void Studio::build()
{
    setObjectName("station");setWindowTitle("LUSTER 凌云光  ·  相机控制台");
    auto *layout=new QVBoxLayout(this);layout->setContentsMargins(0,0,0,0);layout->setSpacing(0);
    layout->addWidget(makeTop());
    auto *central=new QHBoxLayout;central->setContentsMargins(18,16,18,16);central->setSpacing(16);
    auto *left=new QVBoxLayout;left->setSpacing(14);
    view=new Viewer;left->addWidget(view,1);left->addWidget(makeCapture());
    central->addLayout(left,7);central->addWidget(makeControls(),3);
    layout->addLayout(central,1);
    auto *foot=box("foot");auto *bar=new QHBoxLayout(foot);
    bar->setContentsMargins(18,4,20,4);bar->setSpacing(10);
    auto *logBtn=button("events"," 运行记录","log","tool");bar->addWidget(logBtn);
    connect(logBtn,&QPushButton::clicked,this,&Studio::showActivity);
    notice=textLabel("系统就绪","muted");notice->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
    bar->addWidget(notice,1);bar->addWidget(icon("temp","#697d93"));
    sensor=textLabel("相机  — °C","muted");bar->addWidget(sensor);
    bar->addSpacing(7);bar->addWidget(icon("disk","#697d93"));
    disk=textLabel("可用 — GB","muted");bar->addWidget(disk);bar->addSpacing(6);bar->addWidget(rule(true));
    clockLabel=textLabel("");clockLabel->setObjectName("clock");bar->addWidget(clockLabel);
    layout->addWidget(foot);
    resize(1366,790);
}
