#include "studio.h"
#include <algorithm>
#include <cmath>

namespace {
QString linkValue(const QString &iface,const char *field)
{
    if(iface.isEmpty())return {};
    QFile f(QStringLiteral("/sys/class/net/")+iface+"/"+field);
    return f.open(QIODevice::ReadOnly)?QString::fromLatin1(f.readAll().trimmed()):QString();
}

// Original-size luma from the main stream or JPEG. Combine edge contrast
// and fine detail. Ignore the weakest gradients and cap isolated outliers.
double sharpness(const QImage &img,double &detail)
{
    double sum=0, fine=0;
    for(int y=1;y<img.height()-1;y++){
        const auto *up=img.constScanLine(y-1), *line=img.constScanLine(y), *dn=img.constScanLine(y+1);
        for(int x=1;x<img.width()-1;x++){
            int gx=line[x+1]-line[x-1], gy=dn[x]-up[x];
            int lap=line[x-1]+line[x+1]+up[x]+dn[x]-4*line[x];
            sum+=qBound(0,gx*gx+gy*gy-36,40000);
            fine+=qBound(0,lap*lap-64,16000);
        }
    }
    detail=fine/(sum+1.);
    return (sum+.35*fine)/((img.width()-2)*(img.height()-2));
}
double sceneDiff(const QImage &a,const QImage &b)
{
    if(a.size()!=b.size()||a.isNull())return 255;
    int sum=0;
    for(int y=0;y<a.height();++y)for(int x=0;x<a.width();++x)
        sum+=std::abs(int(a.constScanLine(y)[x])-b.constScanLine(y)[x]);
    return double(sum)/(a.width()*a.height());
}
constexpr int StillSettleMs=110;
}

void Studio::setLensBusy(bool b)
{
    movingLens=b;
    for(auto *key:lensButtons)key->setEnabled(!b||key==heldButton||
        (af.active&&key->objectName()!="autofocus"));
    if(af.active && af.search.steps>0)return; // keep the step visible during settling
    lensHint->setText(af.active?"聚焦中，按 Esc 可停止":
                      held?"松开即停，按 Esc 可取消":
                      b?"等待镜头停止确认…":
                      focusGate.pending()?"等待画面稳定，按 Esc 取消":
                      autoFocus->isChecked()?"画面稳定后自动对焦，也可点选目标":"按住调节，松开停止");
}

void Studio::setupLens()
{
    view->setObjectName("liveView");
    view->pick=[this](QPointF pos){if(autoFocus->isChecked())startFocus(pos);};
    connect(autoFocus,&QCheckBox::toggled,this,[this](bool enabled){
        if(!enabled){
            focusGate.cancel();watchReference={};panAfterStop=false;
            followFocus=false;
            if(af.active)cancelLens();
        }
        view->setCursor(enabled?Qt::CrossCursor:Qt::ArrowCursor);
        setLensBusy(movingLens);
        if(enabled){
            requestFocus();
            report("画面稳定后自动对焦中心，也可点击目标。手动调节优先。");
        }
    });
    stepEnd.setSingleShot(true);stepEnd.setTimerType(Qt::PreciseTimer);
    connect(&stepEnd,&QTimer::timeout,this,[this]{endHold();});
    lensBeat.setTimerType(Qt::PreciseTimer);
    connect(&lensBeat,&QTimer::timeout,this,[this]{
        if(!held)return;
        if(!isActiveWindow()||qApp->activeModalWidget()||qApp->activePopupWidget()||
           (heldButton&&(!heldButton->isDown()||!(QGuiApplication::mouseButtons()&Qt::LeftButton)))){
            cancelLens();return;
        }
        if(lens.bytesToWrite()>2||lens.write("+",1)!=1)cancelLens();
    });
    connect(&lens,&QProcess::readyReadStandardOutput,this,[this]{
        lensReply+=lens.readAllStandardOutput();
        if(probing&&held&&af.active&&lensReply.contains("LENS_STARTED\n")&&!stepEnd.isActive())
            stepEnd.start(af.search.pulse);
    });
    connect(&lens,&QProcess::finished,this,[this](int code,QProcess::ExitStatus status){
        lensEnded(!code&&status==QProcess::NormalExit);
    });
    connect(&lens,&QProcess::errorOccurred,this,[this](QProcess::ProcessError error){
        if(error==QProcess::FailedToStart)lensEnded(false);
    });
    hideDetail.setSingleShot(true);
    connect(&hideDetail,&QTimer::timeout,this,[this]{
        view->detail={};view->update();
    });
    connect(&focusGuard,&QTimer::timeout,this,[this]{
        if(af.active && focusSafe() && focusStream &&
           af.streamAge.elapsed()>(af.usingStream?650:1350))streamUnavailable();
    });
}

void Studio::startLens(const QString &cmd,QPushButton *source)
{
    if(closing || !isActiveWindow() || qApp->activeModalWidget())return;
    if(source){
        watchReference={};focusGate.cancel();
        if(af.active){
            // A manual hold takes priority. Wait for the existing worker to
            // confirm STOP, and never start if the user has already let go.
            cancelLens();
            if(lens.state()!=QProcess::NotRunning){
                pendingCommand=cmd;pendingLens=source;
                source->setEnabled(true);source->setDown(true);return;
            }
        }
    }
    if(lens.state()!=QProcess::NotRunning || (source && movingLens)||(!source && !af.active))return;
    if(source){hideDetail.stop();view->detail={};view->update();}
    heldButton=source;held=true;followFocus=false;
    lensCommand=cmd;probing=!source;
    lensReply.clear();
    setLensBusy(true);
    lens.setWorkingDirectory(root);
    lens.start(ipc,{"ptz","hold",cmd});
    if(held){
        lens.write("+",1);
        lensBeat.start(85);
    }
}

void Studio::endHold(bool allowAuto)
{
    if(!held)return;
    held=false;
    followFocus=allowAuto && !probing && lensCommand.startsWith("zoom-") &&
                autoFocus->isChecked() && !direction && view->live && !stopping;
    stepEnd.stop();lensBeat.stop();
    if(heldButton)heldButton->setDown(false);
    heldButton=nullptr;
    if(lens.state()!=QProcess::NotRunning){
        lens.write("-",1);
        lens.closeWriteChannel();
    }
    setLensBusy(true);
}

void Studio::cancelLens()
{
    focusGate.cancel();watchReference={};sceneChanges=0;panAfterStop=false;
    if(pendingLens){pendingLens->setDown(false);pendingLens.clear();}
    followFocus=false;
    if(af.active)finishFocus();
    endHold();setLensBusy(movingLens);
}

void Studio::lensEnded(bool ok)
{
    lensBeat.stop();stepEnd.stop();
    lensReply+=lens.readAllStandardOutput();
    const auto err=QString::fromUtf8(lens.readAllStandardError()).trimmed();
    const bool confirmed=ok && lensReply.contains("LENS_STOPPED\n");
    const bool skip=ok && lensReply.contains("LENS_SKIPPED\n");
    const bool refocus=followFocus && confirmed && !closing;
    const bool refocusPan=panAfterStop && (confirmed||skip) && !closing;
    panAfterStop=false;
    held=followFocus=false;
    if(heldButton)heldButton->setDown(false);
    heldButton=nullptr;
    if(confirmed && lensCommand.startsWith("focus-")){
        lastDirection=lensCommand=="focus-in"?1:-1;
        manualDirection=probing?0:lastDirection;
    }
    if(confirmed && lensCommand.startsWith("zoom-")){
        focused={};lastDirection=manualDirection=0;
    }
    if(probing && af.active && confirmed){
        af.settle.start();
    }else{
        if(af.active)finishFocus();
        setLensBusy(false);
        auto *button=pendingLens.data();
        pendingLens.clear();
        if(button && (confirmed||skip) && button->isDown() &&
           (QGuiApplication::mouseButtons()&Qt::LeftButton)){
            startLens(pendingCommand,button);return;
        }
        if(button)button->setDown(false);
        if(!confirmed && !skip)
            report(err.isEmpty()?"镜头动作未确认，请检查设备并尝试停止镜头。":err,true);
        else if(refocusPan)requestFocus(false,true);
        else if(skip)report("按住时间过短，未启动镜头。");
        else if(refocus)requestFocus(true);
        else report("已收到镜头停止确认。");
    }
    shutdownCheck();
}

void Studio::stopLens()
{
    cancelLens();
    if(lens.state()!=QProcess::NotRunning)return; // hold worker owns STOP and retries
    run({"ptz","stop"},[this](bool ok,const QString&s){report(s,!ok);});
}

void Studio::startFocus(QPointF target,bool automatic)
{
    if(movingLens||closing||!isActiveWindow()||qApp->activeModalWidget())return;
    if(direction){report("请先停止独立云台，再进行聚焦。");return;}
    if(!view->live||view->frame.isNull()||stopping||!lastFrame.isValid()||lastFrame.elapsed()>400){
        report("请先启动预览，等待实时画面稳定后再对焦。");return;
    }
    focusGate.cancel();watchReference={};sceneChanges=0;
    const auto size=view->frame.size();
    const int w=size.width()/4,h=size.height()/4;
    if(w<12||h<12)return;
    int x=qBound(0,qRound(target.x()*size.width())-w/2,size.width()-w);
    int y=qBound(0,qRound(target.y()*size.height())-h/2,size.height()-h);
    hideDetail.stop();view->detail={};view->focusArea=QRect(x,y,w,h);view->update();
    af=Focus{};af.active=true;af.total.start();af.settle.start();
    af.previewSize=size;af.automatic=automatic;
    af.zoom=automatic && zoomPending; af.pan=automatic && panPending;
    af.search.stopOnPlateau=automatic;
    // A deliberate adjustment can leave the drive on the opposite flank.
    if(manualDirection){
        af.search.sign=-manualDirection;af.search.initial=790;af.search.fromManual=true;
    }else if(lastDirection)af.search.sign=lastDirection;
    if(af.zoom)af.search.sign=lensCommand=="zoom-in"?1:-1;
    af.target={qRound(10000.*(x+w*.5)/size.width()),qRound(10000.*(y+h*.5)/size.height())};
    af.drops=linkValue(cameraInterface,"carrier_down_count");
    setLensBusy(true);focusGuard.start(90);
    report("正在测量高清选区，按 Esc 或“停止镜头”可取消。");
    // Do not compete with preview and recording for a third RTSP session.
    if(mode==Record)readFocusStill();
    else startFocusStream();
}

void Studio::finishFocus(QString status,bool error)
{
    af.active=false;focusGuard.stop();
    endFocusStream();
    if(autoFocus->isChecked()&&!status.isEmpty()&&!error){
        watchReference=view->frame.scaled(32,24,Qt::IgnoreAspectRatio,Qt::SmoothTransformation)
                            .convertToFormat(QImage::Format_Grayscale8);
        watchTimer.start();sceneChanges=0;
    }
    if(focusReader){
        auto *p=focusReader.data();focusReader.clear();
        p->disconnect(this);p->kill();p->deleteLater();
    }
    view->focusArea={};
    if(status.isEmpty()||error)view->detail={};
    else hideDetail.start(2600);
    view->update();
    setLensBusy(held||lens.state()!=QProcess::NotRunning);
    if(!status.isEmpty())report(status,error);
}

bool Studio::focusSafe()
{
    if(!af.active)return false;
    QString reason;
    if(!view->live||!lastFrame.isValid()||lastFrame.elapsed()>550||view->frame.size()!=af.previewSize)
        reason="预览中断或尺寸变化";
    else if(!isActiveWindow()||qApp->activeModalWidget()||qApp->activePopupWidget()||direction||closing||stopping)
        reason="窗口或拍摄状态改变";
    else if(af.total.elapsed()>17500 || (focusReader&&af.request.elapsed()>2800))
        reason="高清测量超时";
    else if(!af.drops.isEmpty() && (linkValue(cameraInterface,"carrier_down_count")!=af.drops||linkValue(cameraInterface,"carrier")!="1"))
        reason="eth1 断链，请检查网线和相机供电";
    if(reason.isEmpty())return true;
    cancelLens();report("已中止对焦，"+reason,true);
    return false;
}

void Studio::focusFrame()
{
    if(autoFocus->isChecked() && !direction && !movingLens && !closing && !stopping){
        if(focusGate.pending()){
            auto decision=focusGate.feed(view->frame);
            if(decision!=FocusGate::Wait){
                setLensBusy(false);
                if(decision==FocusGate::Ready && isActiveWindow() && !qApp->activeModalWidget() &&
                   !qApp->activePopupWidget() && (pendingDrops.isEmpty()||
                   linkValue(cameraInterface,"carrier_down_count")==pendingDrops))
                    startFocus({.5,.5},true);
                else report("画面持续变化或连接中断，已跳过本轮对焦。");
            }
        }else watchScene();
    }
    if(!af.active||!af.settle.isValid()||af.settle.elapsed()<StillSettleMs||focusStream||focusReader)return;
    readFocusStill();
}

void Studio::requestFocus(bool zoom,bool pan)
{
    if(pan && probing && !af.active && movingLens && lens.state()!=QProcess::NotRunning &&
       autoFocus->isChecked() && !closing && !stopping){
        panAfterStop=true;return;
    }
    if(!autoFocus->isChecked()||!view->live||closing||stopping||movingLens||direction||
       !isActiveWindow()||qApp->activeModalWidget()||qApp->activePopupWidget())return;
    watchReference={};sceneChanges=0;
    zoomPending=zoom;panPending=pan;
    pendingDrops=linkValue(cameraInterface,"carrier_down_count");
    focusGate.request();
    setLensBusy(false);
}

// Only monitor new scenes after a completed focus. Manual holds, Esc, losing
// focus, missing frames or failed searches must never re-arm the motor.
void Studio::watchScene()
{
    if(watchReference.isNull()||watchTimer.elapsed()<300||!isActiveWindow()||
       qApp->activeModalWidget()||qApp->activePopupWidget())return;
    watchTimer.restart();
    auto small=view->frame.scaled(32,24,Qt::IgnoreAspectRatio,Qt::SmoothTransformation)
                          .convertToFormat(QImage::Format_Grayscale8);
    int delta=0;
    for(int y=6;y<18;++y)
        for(int x=8;x<24;++x)delta+=int(small.constScanLine(y)[x])-watchReference.constScanLine(y)[x];
    delta/=192;
    int changed=0;
    for(int y=6;y<18;++y)
        for(int x=8;x<24;++x)
            changed+=std::abs(int(small.constScanLine(y)[x])-watchReference.constScanLine(y)[x]-delta)>24;
    if(changed<48){sceneChanges=0;return;}
    if(++sceneChanges>=2)requestFocus();
}

void Studio::readFocusStill()
{
    if(!focusSafe())return;
    // Only the child reads/decodes JPEG. Never save measurement images or
    // queue a second request while the camera or a previous step is busy.
    af.settle.invalidate();
    auto *child=new QProcess(this);focusReader=child;af.request.start();
    child->setWorkingDirectory(root);child->setStandardInputFile(QProcess::nullDevice());
    auto done=[this,child](bool ok){
        if(focusReader!=child)return;
        focusReader.clear();child->deleteLater();
        if(!focusSafe())return;
        auto raw=child->readAllStandardOutput();
        QImage img;
        if(ok&&raw.size()<=4200000&&raw.startsWith("P5"))
            img=QImage::fromData(raw,"PGM").convertToFormat(QImage::Format_Grayscale8);
        if(img.width()<16||img.height()<16){
            finishFocus("高清对焦取样失败，请检查相机抓拍和网线。",true);return;
        }
        evaluateFocus(img);
    };
    connect(child,&QProcess::finished,this,[done](int code,QProcess::ExitStatus why){
        done(!code&&why==QProcess::NormalExit);
    });
    connect(child,&QProcess::errorOccurred,this,[done](QProcess::ProcessError e){
        if(e==QProcess::FailedToStart)done(false);
    });
    child->start(ipc,{"focus-sample",QString::number(af.target.x()),QString::number(af.target.y())});
}

void Studio::evaluateFocus(const QImage &img)
{
    if(!view->detail.isNull()&&view->detail.size()!=img.size()){
        finishFocus("拍照分辨率发生变化，已停止对焦。",true);return;
    }
    auto small=img.scaled(12,12,Qt::IgnoreAspectRatio,Qt::SmoothTransformation)
                  .convertToFormat(QImage::Format_Grayscale8);
    if(!af.scene.isNull() && sceneDiff(small,af.scene)>23){
        finishFocus("目标或亮度变化过大，请保持静止后重试。",true);return;
    }
    auto &s=af.search;
    double detail=0;
    double score=sharpness(img,detail);
    if(af.usingStream){
        // A STOP reply predates the encoded response. Reject stale feedback
        // and allow moving edges to settle. Use the median of three frames.
        const double a=af.prior,b=af.prev;
        af.prior=b;af.prev=score;
        if(++af.samples<3)return;
        double lo=std::min({a,b,score}),hi=std::max({a,b,score});
        if(s.steps && hi-lo>hi*.075 && af.settle.elapsed()<510)return;
        if(s.fromManual && !s.turns && s.leg==3 && af.settle.elapsed()<650)return;
        score=a+b+score-lo-hi;
        af.samples=0;
        af.settle.invalidate();
    }
    if(!s.steps)af.scene=small;
    if(score<0.01||(!s.steps&&score<0.8)){
        finishFocus("选区细节不足，请点选轮廓明显的目标或先手动粗调。",true);return;
    }
    // On this 1520-square profile the high-frequency / edge energy ratio
    // separates well-defined edges from blur. Only a hint for auto mode:
    // manual targeting always probes and other profiles use relative scores.
    const bool calibrated=af.usingStream && img.size()==QSize(380,380);
    const double clearDetail = af.pan ? .50 : (af.zoom ? .54 : .73);
    if(!s.steps && af.automatic && calibrated && score>75 && detail>=clearDetail){
        if(af.zoom && af.total.elapsed()<1750){
            // Zoom can trigger a second, delayed change inside the module.
            // Keep sampling without commanding the motor during that change.
            af.settle.start();return;
        }
        view->detail=img;view->detailText="选区细节充足";
        focused={small,img.size(),af.target,af.usingStream,score,detail};
        finishFocus(QString(af.zoom?"当前细节充足，暂不驱动调焦。镜头仍可能微调。复核 %1 秒。":
                            "选区细节充足，保持镜头位置。复核 %1 秒。")
                    .arg(af.total.elapsed()/1000.,0,'f',1));
        return;
    }
    if(!s.steps && s.fromManual && calibrated && detail>.58){
        // Do not use the short pan plateau rule until we have crossed the
        // measured dead travel. A very detailed ROI needs only a small probe.
        s.initial=detail>.74?235:690;
        s.fromManual=detail<=.74;
        s.stopOnPlateau=true;
    }
    if(!s.steps && calibrated && af.zoom && detail<.43)
        s.initial=435; // clear loss of fine edges, start with a coarse correction
    if(!s.steps && focused.score>0 && focused.stream==af.usingStream &&
       focused.size==img.size() && focused.target==af.target && !af.zoom){
        // Reuse a verified focus only when this view still has comparable
        // structure. A different composition has a different contrast scale.
        const double diff=sceneDiff(small,focused.scene);
        if(diff<4.5)s.goal=focused.score;
        if(af.automatic && (diff<4.5 || (af.pan && diff<16)) &&
           score>=focused.score*.92 && detail>=focused.detail*.88){
            view->detail=img;view->detailText="清晰度保持";
            finishFocus(QString("清晰度保持，已跳过镜头往返。复核 %1 秒。")
                        .arg(af.total.elapsed()/1000.,0,'f',1));
            return;
        }
    }
    if(qEnvironmentVariableIsSet("IPC_AF_TRACE"))
        qInfo()<<"AF"<<af.total.elapsed()<<s.steps<<s.sign<<s.pulse<<score<<detail;
    // Once a soft target has recovered strong edges, avoid driving beyond
    // the high-contrast region just to see contrast drop on the other side.
    if(calibrated && s.steps && score>s.first*1.15 && score>=s.best*.97 &&
       detail>.61 && score>75)s.goal=score;
    auto result=af.verify;
    if(result==FocusSearch::More){
        result=s.next(score);
        // Validate the settled image, including encoder/drive lag, before
        // reporting a peak. Keep the same stream; do not count another move.
        if(af.usingStream && result!=FocusSearch::More && result!=FocusSearch::Uncertain){
            af.verify=result; af.settle.start();
            lensHint->setText("正在复核清晰度…");return;
        }
    }else{
        s.last=score;
        if(score<s.best*.90 || score<s.first*.93)result=FocusSearch::Uncertain;
    }
    // Delayed encoder updates can change the conclusion on the last sample.
    if(result==FocusSearch::Peak || result==FocusSearch::Plateau)
        result=score>=s.first*1.05?FocusSearch::Peak:FocusSearch::Plateau;
    int delta=qRound(100*(score/s.first-1));
    const auto change=QString("%1%2%").arg(delta>=0?"+":"").arg(delta);
    view->detail=img;
    view->detailText=QString("%1  %2").arg(af.usingStream?"主码流":"高清抓拍",change);view->update();
    if(result!=FocusSearch::More){
        const auto summary=QString("  %1 %2 秒，清晰度 %3 → %4（%5）")
            .arg(af.usingStream?"主码流":"高清抓拍").arg(af.total.elapsed()/1000.,0,'f',1)
            .arg(s.first,0,'f',1).arg(score,0,'f',1).arg(change);
        if((result==FocusSearch::Peak || (result==FocusSearch::Plateau && s.low<s.first*.93))
           && score>=s.best*.93)
            focused={small,img.size(),af.target,af.usingStream,score,detail};
        switch(result){
        case FocusSearch::Uncertain:
            finishFocus("未能回到最佳清晰度，请重新点选或手动调焦。"+summary,true);break;
        case FocusSearch::Boundary:
            finishFocus("达到本次搜索范围，仍可再次对焦。"+summary);break;
        case FocusSearch::Plateau:
            finishFocus(s.low>s.first*.96?"未测到明显改善，可点选文字边缘或手动微调。"+summary:
                                         "已接近本轮最高值，未测到明显改善。"+summary);break;
        default: finishFocus("自动聚焦完成。"+summary);break;
        }
        return;
    }
    startLens(s.sign>0?"focus-in":"focus-out");
    lensHint->setText(QString("第 %1 步   %2   清晰度 %3").arg(s.steps)
                      .arg(s.returning?"回调":s.sign>0?"聚焦 +":"聚焦 −").arg(change));
}
