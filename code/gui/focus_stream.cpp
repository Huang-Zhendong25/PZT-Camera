#include "studio.h"
#include <QtEndian>
#include <ctime>

namespace {
qint64 monotonicMs()
{
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC,&t);
    return qint64(t.tv_sec)*1000+t.tv_nsec/1000000;
}
}

void Studio::startFocusStream()
{
    auto *child=new QProcess(this);
    focusStream=child;
    child->setWorkingDirectory(root);
    child->setStandardInputFile(QProcess::nullDevice());
    child->setStandardErrorFile(QProcess::nullDevice());
    connect(child,&QProcess::readyReadStandardOutput,this,[this,child]{
        if(focusStream==child)readFocusStream();
    });
    connect(child,&QProcess::finished,this,[this,child]{
        if(focusStream==child)streamUnavailable();
    });
    connect(child,&QProcess::errorOccurred,this,[this,child](QProcess::ProcessError e){
        if(focusStream==child&&e==QProcess::FailedToStart)streamUnavailable();
    });
    af.streamAge.start();
    child->start(ipc,{"focus-stream",QString::number(af.target.x()),QString::number(af.target.y())});
}

void Studio::endFocusStream()
{
    auto *p=focusStream.data();
    if(!p)return;
    focusStream.clear();
    af.buffer.clear();
    p->disconnect(this);
    if(p->state()==QProcess::NotRunning){p->deleteLater();return;}
    connect(p,&QProcess::finished,p,&QObject::deleteLater);
    p->terminate();
    QTimer::singleShot(850,p,[p]{
        if(p->state()!=QProcess::NotRunning)p->kill();
        else p->deleteLater();
    });
}

void Studio::streamUnavailable()
{
    endFocusStream();
    if(!focusSafe())return;
    // Scores from the main encoder and JPEG are not interchangeable.
    if(af.usingStream){
        cancelLens();
        report("主码流测焦中断，已取消调焦。请检查网络后重试。",true);
    }else readFocusStill();
}

void Studio::readFocusStream()
{
    auto &buf=af.buffer;
    buf+=focusStream->readAllStandardOutput();
    if(buf.size()>16*1024*1024){streamUnavailable();return;}
    qsizetype off=0,latest=-1;
    int width=0,height=0;
    qint64 stamp=0;
    while(buf.size()-off>=20){
        const auto *b=buf.constData()+off;
        const auto w=qFromLittleEndian<quint32>(b+4),h=qFromLittleEndian<quint32>(b+8);
        if(memcmp(b,"AFY1",4)||w<16||h<16||w>2000||h>2000){
            streamUnavailable();return;
        }
        const auto count=qsizetype(w)*h+20;
        if(buf.size()-off<count)break;
        stamp=qFromLittleEndian<qint64>(b+12);
        width=int(w);height=int(h);
        latest=off+20;off+=count;
    }
    if(latest<0)return;
    const qint64 now=monotonicMs();
    // Never use a queued image from before STOP or an old frame after a stall.
    if(stamp<=af.lastStamp||stamp>now||stamp<now-230){
        buf.remove(0,off);return;
    }
    af.streamAge.start();
    af.lastStamp=stamp;
    if(!af.settle.isValid() || (af.search.steps && af.settle.elapsed()-(now-stamp)<130)){
        buf.remove(0,off);return;
    }
    const auto *y=reinterpret_cast<const uchar*>(buf.constData()+latest);
    auto img=QImage(y,width,height,width,QImage::Format_Grayscale8).copy();
    buf.remove(0,off);
    if(!focusSafe())return;
    af.usingStream=true;
    evaluateFocus(img);
}
