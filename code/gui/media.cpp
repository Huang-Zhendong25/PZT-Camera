#include "studio.h"
#include <QtEndian>

void Studio::setupMedia()
{
    server.setSocketOptions(QLocalServer::UserAccessOption);
    connect(&server,&QLocalServer::newConnection,this,[this]{
        auto *peer=server.nextPendingConnection();
        if(!peer)return;
        if(channel||mode==Idle){peer->abort();peer->deleteLater();return;}
        channel=peer;server.close();
        peer->setReadBufferSize(5*1024*1024);
        connect(peer,&QLocalSocket::readyRead,this,&Studio::readFrames);
        connect(peer,&QLocalSocket::disconnected,this,[this,peer]{
            if(channel==peer)channel.clear();
            peer->deleteLater();
        });
        readFrames();
    });
    media.setStandardInputFile(QProcess::nullDevice());
    media.setProcessChannelMode(QProcess::MergedChannels);
    connect(&media,&QProcess::readyRead,this,[this]{processLines();});
    connect(&media,&QProcess::started,this,[this]{if(stopping)media.terminate();});
    connect(&media,&QProcess::finished,this,[this](int status,QProcess::ExitStatus why){
        mediaEnded(status==0&&why==QProcess::NormalExit);
    });
    connect(&media,&QProcess::errorOccurred,this,[this](QProcess::ProcessError e){
        if(e==QProcess::FailedToStart)mediaEnded(false);
    });
}

// Accept only bounded frames from the private local socket. The producer keeps
// the latest frame while busy. Drain any coalesced frames before scheduling paint.
void Studio::readFrames()
{
    if(!channel)return;
    packet.append(channel->readAll());
    qsizetype at=0,last=-1;
    int w=0,h=0;
    while(packet.size()-at>=12){
        auto *b=packet.constData()+at;
        auto width=qFromLittleEndian<quint32>(b+4),height=qFromLittleEndian<quint32>(b+8);
        if(memcmp(b,"BGRX",4)||!width||!height||width>1280||height>800){
            channel->abort();packet.clear();
            report("预览帧格式无效，已断开显示通道",true);return;
        }
        qsizetype len=12+width*height*4;
        if(packet.size()-at<len)break;
        last=at+12;w=int(width);h=int(height);at+=len;
    }
    if(last<0)return;
    const uchar *px=reinterpret_cast<const uchar*>(packet.constData()+last);
    view->frame=QImage(px,w,h,w*4,QImage::Format_RGB32).copy();
    packet.remove(0,at);
    const bool first=!received;
    view->live=true;received=true;
    if(first)requestFocus();
    lastFrame.start();focusFrame();view->update();
}

void Studio::processLines(bool finish)
{
    logs+=media.readAll();
    if(finish)logs+='\n';
    for(;;){
        auto cut=logs.indexOf('\n');
        if(cut<0)break;
        auto line=QString::fromUtf8(logs.constData(),cut).trimmed();logs.remove(0,cut+1);
        if(line.isEmpty()||line.startsWith("mpp[")||line.startsWith("rga_api"))continue;
        if(line.startsWith("预览解码 ")){
            view->decoder=line.contains("MPP")?"MPP 硬解":"软件解码";continue;
        }
        if(line.startsWith("开始录制 ")&&mode==Record){
            recording.start();view->writing=true;view->duration="00:00:00";view->update();
        }
        if(line.startsWith("正在预览")&&view->writing)continue;
        bool error=line.contains("失败")||line.contains("中断")||line.contains("不完整")||
                   line.contains("损坏")||line.contains("未能")||line.contains("异常，");
        report(line,error);
    }
    if(logs.size()>16384)logs.clear();
}

void Studio::startMedia(Mode next)
{
    if(mode!=Idle||closing||next==Idle)return;
    const auto token=QUuid::createUuid().toString(QUuid::Id128);
    if(!server.listen("luster-"+token)){
        report("预览通道创建失败，"+server.errorString(),true);return;
    }
    packet.clear();logs.clear();received=false;
    ++session;
    mode=next;stopping=false;follow=Idle;recording.invalidate();lastFrame.invalidate();
    view->decoder.clear();
    auto env=QProcessEnvironment::systemEnvironment();
    env.insert("IPC_GUI_SOCKET",server.fullServerName());
    media.setProcessEnvironment(env);
    media.setWorkingDirectory(root);
    const QString output=web->isChecked()?"gui+web":"gui";
    QStringList args;
    if(mode==Preview)args<<"preview"<<output;
    else{
        args<<"record"<<"--stream"<<(stream->currentIndex()?"sub":"main")<<"--view"<<output;
        if(seconds->value()>0)args<<"--seconds"<<QString::number(seconds->value());
    }
    updateMedia();
    report(mode==Preview?"正在连接预览码流…":"正在等待录像首个关键帧…");
    media.start(ipc,args);
    const unsigned id=session;
    QTimer::singleShot(12000,this,[this,id]{
        if(session==id && mode!=Idle && !received){
            view->state="尚未收到预览帧";view->hint="请检查辅码流和网络连接";view->update();
        }
    });
}

void Studio::stopMedia(Mode next)
{
    follow=next;
    if(mode==Idle||stopping)return;
    cancelLens();stopping=true;updateMedia();
    report(mode==Record?"正在结束录像并保存文件…":"正在停止预览…");
    // Signal only our own worker. Another terminal may have acquired the lock.
    if(media.state()==QProcess::Running)media.terminate();
}

void Studio::mediaEnded(bool ok)
{
    cancelLens();
    processLines(true);
    if(channel){
        auto *peer=channel.data();channel.clear();peer->abort();peer->deleteLater();
    }
    server.close();packet.clear();
    const Mode prior=mode;
    Mode next=closing?Idle:follow;
    if(prior==Record&&!stopping&&ok&&resume&&seconds->value()>0)
        next=Preview;
    if(!ok && !(stopping&&prior==Preview)){
        report((prior==Record?"录像未确认完成":"预览失败")+QString("，请查看运行记录"),true);
        next=Idle;
    }
    if(prior==Record)resume=false;
    stopping=false;follow=Idle;mode=Idle;
    view->frame={};view->detail={};view->live=false;view->writing=false;
    updateMedia();shutdownCheck();
    if(next!=Idle)startMedia(next);
}

void Studio::updateMedia()
{
    auto label=[](QPushButton *b,bool active,const QString &s,const QString &icon){
        b->setText(" "+s); b->setIcon(glyph(active?"stop":icon,Qt::white));
    };
    label(previewBtn,mode==Preview,mode==Idle?"开始预览":mode==Preview?"停止预览":"随录预览","play");
    label(recordBtn,mode==Record,mode==Record?"停止录像":"开始录像","record");
    previewBtn->setEnabled(!stopping&&mode!=Record);
    recordBtn->setEnabled(!stopping);
    stream->setEnabled(mode!=Record&&!stopping);
    seconds->setEnabled(mode!=Record&&!stopping);
    web->setEnabled(mode==Idle&&!stopping);
    view->state=mode==Idle?"预览未开启":stopping?"正在结束任务":"正在连接相机";
    view->hint=mode==Idle?"点击「开始预览」查看实时画面":"正在等待视频流";
    view->update();
}
