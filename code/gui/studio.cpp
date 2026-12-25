#include "studio.h"

namespace {
QString cleanText(QString s)
{
    s.replace(QRegularExpression("rtsp://[^\\s]*",QRegularExpression::CaseInsensitiveOption),"RTSP");
    return s.trimmed().left(4096);
}
}

Studio::Studio(const QString &path,QString interfaceName):ipc(path),root(QFileInfo(path).absolutePath()),cameraInterface(interfaceName)
{
    build();
    setupLens();
    setupMedia();
    updateMedia();
    qApp->installEventFilter(this);
    heartbeat.setInterval(60);
    heartbeat.setTimerType(Qt::PreciseTimer);
    connect(&heartbeat,&QTimer::timeout,this,[this]{
        if(!direction||!armed)return;
        if(!isActiveWindow()||QApplication::activeModalWidget()||
           (!keyHeld && !(QGuiApplication::mouseButtons() & Qt::LeftButton))){
            release();return;
        }
        if(motor.bytesToWrite()==0)motor.write(&direction,1);
        else release();
    });
    connect(&motor,&QProcess::readyReadStandardOutput,this,[this]{
        motorBuffer+=motor.readAllStandardOutput();
        if(!motorBuffer.contains("READY\n")||armed||closing)return;
        armed=true;pad->setEnabled(true);
        armBtn->setText("断开");armBtn->setEnabled(true);
        portState->setText("串口已打开");
        setFocus(Qt::OtherFocusReason);
        report("串口已打开，按住方向键移动，松开或按空格停止。请目视确认实际状态。");
    });
    connect(&motor,&QProcess::finished,this,[this]{motorEnded();});
    connect(&motor,&QProcess::errorOccurred,this,[this](QProcess::ProcessError e){
        if(e==QProcess::FailedToStart)motorEnded();
    });

    auto *clock=new QTimer(this);
    connect(clock,&QTimer::timeout,this,&Studio::updateClock);
    clock->start(500);updateClock();
    auto *poll=new QTimer(this);
    connect(poll,&QTimer::timeout,this,[this]{
        if(!closing && !QApplication::activeModalWidget() && !movingLens && mode==Idle && !direction)
            pollDevices();
    });
    poll->start(30000);
    QTimer::singleShot(0,this,[this]{pollDevices();});
}

Studio::~Studio(){
    qApp->removeEventFilter(this);
    closing=true;
    cancelLens();
    if(lens.state()!=QProcess::NotRunning)lens.waitForFinished(20000);
    if(motor.state()!=QProcess::NotRunning){
        motor.write("SQ",2);motor.closeWriteChannel();motor.waitForFinished(1000);
    }
    if(media.state()!=QProcess::NotRunning){
        media.terminate();media.waitForFinished(12000);
    }
}

void Studio::report(QString s,bool error)
{
    s=cleanText(s); if(s.isEmpty())return;
    if(activity.size()>=150)activity.removeFirst();
    activity.append(QTime::currentTime().toString("HH:mm:ss")+"    "+s);
    notice->setStyleSheet(error?"color:#bc3040;":"color:#52647b;");
    notice->setToolTip(s);
    notice->setText(notice->fontMetrics().elidedText(s.simplified(),Qt::ElideRight,qMax(180,notice->width()-2)));
}

// Arguments stay separate, especially user paths. Passwords never pass through Qt.
void Studio::run(const QStringList &args,Done done)
{
    if(closing)return;
    auto *p=new QProcess(this);
    p->setProperty("readOnlyProbe",args.first()=="check"||args.first()=="temp"||args==QStringList{"gimbal","list"});
    ++jobs;
    p->setWorkingDirectory(root);
    p->setStandardInputFile(QProcess::nullDevice());
    p->setProcessChannelMode(QProcess::MergedChannels);
    auto finish=[this,p,done](bool ok){
        if(p->property("done").toBool())return;
        p->setProperty("done",true);
        const auto s=cleanText(QString::fromUtf8(p->readAll()));
        p->deleteLater();
        --jobs;
        if(!closing)done(ok,s.isEmpty()&&!ok?"执行失败，请检查设备与 ipc 程序":s);
        shutdownCheck();
    };
    connect(p,&QProcess::finished,this,[finish](int code,QProcess::ExitStatus exit){
        finish(exit==QProcess::NormalExit && code==0);
    });
    connect(p,&QProcess::errorOccurred,this,[finish](QProcess::ProcessError e){
        if(e==QProcess::FailedToStart)finish(false);
    });
    p->start(ipc,args);
}

void Studio::pollDevices(bool manual)
{
    if(checking||closing)return;
    if(motor.state()==QProcess::NotRunning)run({"gimbal","list"},[this](bool ok,const QString &s){
        if(motor.state()!=QProcess::NotRunning)return;
        QString old=port->currentText();
        QStringList ports;
        if(ok){
            auto it=QRegularExpression("(?m)^(/dev/tty(?:USB|ACM)[0-9]+)\\s+可读写").globalMatch(s);
            while(it.hasNext())ports.append(it.next().captured(1));
        }
        port->clear();port->addItems(ports);
        port->setCurrentIndex(ports.size()==1?0:ports.indexOf(old));
        port->setPlaceholderText(ports.isEmpty()?"无可用串口":"选择 USB 串口");
        port->setToolTip(s);
        armBtn->setEnabled(port->currentIndex()>=0);
    });
    checking=true;checkBtn->setEnabled(false);
    run({"check"},[this,manual](bool ok,const QString &msg){
        checking=false;checkBtn->setEnabled(true);
        cameraState->setText(ok?"●  相机在线":"●  相机未就绪");
        cameraState->setProperty("online",ok);
        cameraState->style()->unpolish(cameraState);cameraState->style()->polish(cameraState);
        cameraState->setToolTip(msg);
        if(manual||(!ok && activity.isEmpty())){
            QFile carrier("/sys/class/net/eth1/carrier");
            if(!ok && carrier.open(QIODevice::ReadOnly) && carrier.readAll().trimmed()=="0")
                report("eth1 未检测到网线连接，请检查相机供电和接线",true);
            else report(msg,!ok);
        }
        if(!ok){sensor->setText("相机  — °C");return;}
        run({"temp"},[this](bool success,const QString &s){
            auto m=QRegularExpression("temp=([-+0-9.eE]+)").match(s);
            sensor->setText("相机  "+(success&&m.hasMatch()?m.captured(1):"—")+" °C");
            sensor->setToolTip(s);
        });
    });
}

void Studio::updateClock()
{
    clockLabel->setText(QTime::currentTime().toString("HH:mm:ss"));
    if(!lastSpace.isValid()||lastSpace.elapsed()>=5000){
        lastSpace.start();
        QStorageInfo storage(root);
        disk->setText(QString("可用 %1 GB").arg(storage.bytesAvailable()/1e9,0,'f',1));
    }
    if(view->writing && recording.isValid()){
        qint64 n=recording.elapsed()/1000;
        QString t=QString("%1:%2:%3").arg(n/3600,2,10,QChar('0')).arg(n/60%60,2,10,QChar('0')).arg(n%60,2,10,QChar('0'));
        if(t!=view->duration){view->duration=t;view->update();}
    }
    if(view->live && lastFrame.isValid() && lastFrame.elapsed()>2200){
        view->live=false;view->frame={};view->state="预览画面中断";
        view->hint=mode==Record?"录像独立运行，请查看下方状态":"正在等待视频流恢复";
        view->update();
    }
}

void Studio::connectMotor()
{
    if(armed||port->currentIndex()<0||closing)return;
    armBtn->setEnabled(false);port->setEnabled(false);interval->setEnabled(false);
    portState->setText("连接中…");motorBuffer.clear();
    motor.setWorkingDirectory(root);
    motor.start(ipc,{"gimbal","keys","--pipe","--port",port->currentText(),
                     "--interval",interval->currentText().section(' ',0,0)});
}
void Studio::press(char d,bool keyboard)
{
    if(!armed||closing||!isActiveWindow()||QApplication::activeModalWidget()||direction==d)return;
    if(af.active||followFocus||focusGate.pending()||pendingLens||panAfterStop)cancelLens();
    watchReference={};
    if(direction)release();
    direction=d;keyHeld=keyboard;
    arrows.value(d)->setDown(true);
    motor.write(QByteArray("S")+d);
    heartbeat.start();
}
void Studio::release(char d)
{
    if(d && direction!=d)return;
    heartbeat.stop();
    const bool stopped=armed && motor.write("S",1)==1;
    if(direction)arrows.value(direction)->setDown(false);
    direction=0;keyHeld=false;
    if(d && stopped)requestFocus(false,true);
}
void Studio::disarm()
{
    release();
    if(motor.state()==QProcess::NotRunning)return;
    armed=false;pad->setEnabled(false);armBtn->setEnabled(false);
    motor.write("Q",1);motor.closeWriteChannel();
}
void Studio::motorEnded()
{
    focusGate.cancel();panAfterStop=false;
    armed=false;release();pad->setEnabled(false);
    portState->setText("未连接");armBtn->setText("连接");
    port->setEnabled(true);interval->setEnabled(true);armBtn->setEnabled(port->currentIndex()>=0);
    auto err=QString::fromUtf8(motor.readAllStandardError()).trimmed();
    if(err.isEmpty()&&(motor.exitCode()!=0||motor.exitStatus()!=QProcess::NormalExit||
                        motor.error()==QProcess::FailedToStart))err="云台控制进程异常，请检查设备是否停止";
    report(err.isEmpty()?"云台控制已退出，请确认云台已停止":err,!err.isEmpty());
    shutdownCheck();
}

bool Studio::eventFilter(QObject *o,QEvent *event)
{
    auto t=event->type();
    if(t==QEvent::ApplicationDeactivate || ((t==QEvent::WindowDeactivate||t==QEvent::Hide)&&o==this)){
        cancelLens();
        if(armed)release();
    }
    if((held||af.active||followFocus||pendingLens||panAfterStop||focusGate.pending()) && t==QEvent::KeyPress){
        auto key=static_cast<QKeyEvent*>(event)->key();
        if(key==Qt::Key_Escape||key==Qt::Key_Space){
            cancelLens();
            if(armed)release();
            return true;
        }
    }
    if(!armed)return false;
    if(t!=QEvent::KeyPress && t!=QEvent::KeyRelease)return false;
    auto *e=static_cast<QKeyEvent*>(event);
    char d=0;
    switch(e->key()){
    case Qt::Key_Up: d='U';break;
    case Qt::Key_Down: d='D';break;
    case Qt::Key_Left: d='L';break;
    case Qt::Key_Right: d='R';break;
    default: break;
    }
    if(t==QEvent::KeyRelease && d && keyHeld && d==direction){
        if(!e->isAutoRepeat())release(d);
        return true;
    }
    if(!isActiveWindow() || qApp->activeModalWidget()||qApp->activePopupWidget())return false;
    if(e->key()==Qt::Key_Space||e->key()==Qt::Key_Escape){release();return true;}
    if(e->key()==Qt::Key_C && e->modifiers()&Qt::ControlModifier){
        if(t==QEvent::KeyPress&&!e->isAutoRepeat())disarm();
        return true;
    }
    auto *focus=QApplication::focusWidget();
    if(!d || qobject_cast<QAbstractSpinBox*>(focus)||qobject_cast<QComboBox*>(focus)
       ||qobject_cast<QLineEdit*>(focus)||e->modifiers()!=Qt::NoModifier)return false;
    if(t==QEvent::KeyPress && !e->isAutoRepeat())press(d,true);
    return true;
}

void Studio::showActivity()
{
    cancelLens();release();
    QDialog dlg(this);dlg.setWindowTitle("本次运行记录");dlg.resize(750,470);
    auto *v=new QVBoxLayout(&dlg);auto *t=new QPlainTextEdit;
    t->setReadOnly(true);t->setPlainText(activity.join("\n\n"));t->moveCursor(QTextCursor::End);
    v->addWidget(t);
    auto *b=button("ok","关闭");connect(b,&QPushButton::clicked,&dlg,&QDialog::accept);
    v->addWidget(b,0,Qt::AlignRight);dlg.exec();
}

void Studio::showLibrary()
{
    cancelLens();release();
    QDialog dlg(this);dlg.setWindowTitle("影像库");dlg.resize(835,510);
    auto *layout=new QVBoxLayout(&dlg);auto *tabs=new QTabBar;
    tabs->addTab("照片");tabs->addTab("录像");tabs->setExpanding(false);layout->addWidget(tabs);
    auto *table=new QTableWidget(0,3);table->setObjectName("files");table->setShowGrid(false);
    table->setHorizontalHeaderLabels({"文件名","保存时间","大小"});
    table->verticalHeader()->hide();table->verticalHeader()->setDefaultSectionSize(38);
    table->horizontalHeader()->setSectionResizeMode(0,QHeaderView::Stretch);
    table->setColumnWidth(1,195);table->setColumnWidth(2,118);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    layout->addWidget(table);
    auto *h=new QHBoxLayout;auto *folder=textLabel("","muted");folder->setWordWrap(true);
    auto *open=button("open","打开文件夹","folder");h->addWidget(folder,1);h->addWidget(open);layout->addLayout(h);
    auto refresh=[=](int video){
        QDir dir(root+(video?"/videos":"/photos"));
        auto files=dir.entryInfoList(video?QStringList{"*.mkv"}:QStringList{"*.jpeg","*.jpg"},
                                     QDir::Files|QDir::NoSymLinks,QDir::Time);
        table->setRowCount(0);table->setRowCount(files.size());
        for(int i=0;i<files.size();++i){
            auto f=files.at(i);
            auto *name=new QTableWidgetItem(f.fileName());name->setData(Qt::UserRole,f.absoluteFilePath());
            table->setItem(i,0,name);
            table->setItem(i,1,new QTableWidgetItem(f.lastModified().toString("yyyy-MM-dd HH:mm:ss")));
            table->setItem(i,2,new QTableWidgetItem(QLocale().formattedDataSize(f.size())));
        }
        folder->setText(QString("%1 项   ·   %2").arg(files.size()).arg(dir.path()));
        open->setEnabled(dir.exists());open->setProperty("folder",dir.path());
    };
    refresh(0);
    connect(tabs,&QTabBar::currentChanged,&dlg,refresh);
    auto launch=[&dlg](const QString &file){
        if(!QDesktopServices::openUrl(QUrl::fromLocalFile(file)))
            QMessageBox::information(&dlg,"影像库","未找到可用的关联程序，请直接访问文件夹。");
    };
    connect(open,&QPushButton::clicked,&dlg,[=]{launch(open->property("folder").toString());});
    connect(table,&QTableWidget::cellDoubleClicked,&dlg,[=](int i,int){launch(table->item(i,0)->data(Qt::UserRole).toString());});
    dlg.exec();
}
void Studio::requestClose()
{
    if(closing)return;
    closing=true;follow=Idle;resume=false;
    cancelLens();disarm();stopMedia();
    // Only cancel disposable checks. Let photo, timed lens stop and muxer finish.
    for(auto *job:findChildren<QProcess*>(QString(),Qt::FindDirectChildrenOnly))
        if(job->property("readOnlyProbe").toBool() && job->state()==QProcess::Running)job->kill();
    setEnabled(false);report("正在等待后台任务安全结束…");
    shutdownCheck();
}
void Studio::shutdownCheck()
{
    if(closing&&!jobs&&!movingLens&&mode==Idle&&motor.state()==QProcess::NotRunning)
        QTimer::singleShot(0,this,[this]{close();});
}
void Studio::closeEvent(QCloseEvent *e)
{
    if(closing){
        if(!jobs&&!movingLens&&mode==Idle&&motor.state()==QProcess::NotRunning)e->accept();
        else e->ignore();
        return;
    }
    cancelLens();release();e->ignore();
    if(mode==Record && QMessageBox::question(this,"结束录像","停止录制并保存文件后退出？",
            QMessageBox::Yes|QMessageBox::No,QMessageBox::No)!=QMessageBox::Yes)return;
    requestClose();
}
