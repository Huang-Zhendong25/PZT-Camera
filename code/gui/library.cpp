// Local playback only. Keep codec work off the UI thread and never enqueue a
// backlog of rendered frames. The preview and recorder have separate workers.
#include <gst/app/gstappsink.h>
#include <gst/video/video.h>
extern "C" {
#include <libavformat/avformat.h>
}
#include "studio.h"
#include <atomic>

namespace {

struct Snapshot {
    unsigned generation=0;
    QImage frame;
    QString message,decoder;
    QSize original;
    int position=0, duration=0; // milliseconds
    bool paused=false, ended=false;
};

class Decoder final : public QObject {
    QTimer *poll=new QTimer(this);
    QMutex lock;
    Snapshot state, output;
    bool dirty=false;
    GstElement *pipe=nullptr, *sink=nullptr;
    GstBus *bus=nullptr;
    QString file;
    QSize target;
    bool hevc=false,hardware=false,received=false;
    QElapsedTimer pending;
    void publish() { QMutexLocker guard(&lock);output=state;dirty=true; }
    void stop(){
        poll->stop();
        if(pipe)gst_element_set_state(pipe,GST_STATE_NULL);
        if(bus)gst_object_unref(bus);
        if(sink)gst_object_unref(sink);
        if(pipe)gst_object_unref(pipe);
        bus=nullptr;pipe=sink=nullptr;
    }
    void error(QString message){
        stop();state.frame={};state.message=message;publish();
    }
    // The recorder writes a single H.264/H.265 stream in Matroska. Explicitly
    // select this demuxer rather than accepting playlists or external resources.
    bool probe(){
        AVFormatContext *ctx=nullptr;
        auto *fmt=av_find_input_format("matroska");
        if(!fmt||avformat_open_input(&ctx,QFile::encodeName(file).constData(),fmt,nullptr)<0)
            return false;
        bool good=false;
        for(unsigned i=0;i<ctx->nb_streams;++i){
            const auto *p=ctx->streams[i]->codecpar;
            if(p->codec_type!=AVMEDIA_TYPE_VIDEO)continue;
            hevc=p->codec_id==AV_CODEC_ID_HEVC;
            state.original=QSize(p->width,p->height);
            good=(hevc||p->codec_id==AV_CODEC_ID_H264)&&!state.original.isEmpty()&&
                 p->width<=8192&&p->height<=8192;
            break;
        }
        if(ctx->duration>0)state.duration=int(qMin<int64_t>(ctx->duration/1000,INT_MAX));
        avformat_close_input(&ctx);
        return good;
    }
    bool start(bool useHardware){
        stop();hardware=useHardware;received=false;
        const auto codec=hevc?"h265":"h264";
        QString decoder=hardware?
            QString("mppvideodec format=BGRx width=%1 height=%2 ! video/x-raw,format=BGRx")
                .arg(target.width()).arg(target.height()):
            QString("avdec_%1 max-threads=4 ! videoscale ! video/x-raw,width=%2,height=%3 ! "
                    "videoconvert ! video/x-raw,format=BGRx")
                .arg(codec).arg(target.width()).arg(target.height());
        auto launch=QString("filesrc name=input ! matroskademux name=d d.video_0 ! "
                            "%1parse ! %2 ! appsink name=output sync=true max-buffers=2 "
                            "drop=true wait-on-eos=false enable-last-sample=false").arg(codec,decoder);
        GError *problem=nullptr;
        pipe=gst_parse_launch(launch.toLatin1().constData(),&problem);
        if(problem){g_error_free(problem);return false;}
        if(!pipe||!GST_IS_BIN(pipe))return false;
        auto *src=gst_bin_get_by_name(GST_BIN(pipe),"input");
        if(!src)return false;
        g_object_set(src,"location",QFile::encodeName(file).constData(),nullptr);
        gst_object_unref(src);
        sink=gst_bin_get_by_name(GST_BIN(pipe),"output");
        bus=gst_element_get_bus(pipe);
        if(!sink||!bus)return false;
        state.decoder=hardware?"MPP 硬解":"软件解码";
        if(gst_element_set_state(pipe,state.paused?GST_STATE_PAUSED:GST_STATE_PLAYING)==GST_STATE_CHANGE_FAILURE)
            return false;
        pending.start();poll->start(16);
        return true;
    }
    void fallback(){
        if(hardware && start(false)){
            if(state.position>0){
                gst_element_get_state(pipe,nullptr,nullptr,GST_SECOND);
                seek(state.position);
            }
            return;
        }
        error("视频解码失败，请检查录像是否完整");
    }
    QImage copyImage(GstSample *sample){
        GstVideoInfo info;
        GstVideoFrame map;
        if(!gst_video_info_from_caps(&info,gst_sample_get_caps(sample))||
           GST_VIDEO_INFO_FORMAT(&info)!=GST_VIDEO_FORMAT_BGRx||
           !gst_video_frame_map(&map,&info,gst_sample_get_buffer(sample),GST_MAP_READ))return {};
        auto *p=static_cast<const uchar*>(GST_VIDEO_FRAME_PLANE_DATA(&map,0));
        auto pitch=GST_VIDEO_FRAME_PLANE_STRIDE(&map,0);
        QImage img;
        if(p&&pitch>=4*info.width)
            img=QImage(p,info.width,info.height,pitch,QImage::Format_RGB32).copy();
        gst_video_frame_unmap(&map);
        return img;
    }
    void pump(){
        if(!pipe)return;
        auto *msg=gst_bus_pop_filtered(bus,GstMessageType(GST_MESSAGE_ERROR|GST_MESSAGE_EOS));
        const bool eos=msg&&GST_MESSAGE_TYPE(msg)==GST_MESSAGE_EOS;
        if(msg){
            gst_message_unref(msg);
            if(!eos){fallback();return;}
        }
        auto *sample=state.paused?gst_app_sink_try_pull_preroll(GST_APP_SINK(sink),0):
                                  gst_app_sink_try_pull_sample(GST_APP_SINK(sink),0);
        if(sample){
            state.frame=copyImage(sample);gst_sample_unref(sample);
            if(state.frame.isNull()){fallback();return;}
            gint64 at=0;
            if(gst_element_query_position(pipe,GST_FORMAT_TIME,&at)&&at>=0)
                state.position=int(qMin<gint64>(at/GST_MSECOND,INT_MAX));
            if(!state.duration&&gst_element_query_duration(pipe,GST_FORMAT_TIME,&at)&&at>0)
                state.duration=int(qMin<gint64>(at/GST_MSECOND,INT_MAX));
            pending.restart();received=true;publish();
        }
        if(eos){
            if(!received&&state.frame.isNull()){fallback();return;}
            state.ended=true;state.paused=true;
            if(state.duration)state.position=state.duration;
            publish();poll->stop();
        }else if(received&&state.paused)poll->stop();
        else if(pending.elapsed()>5500)fallback();
    }
public:
    std::atomic<unsigned> requested{0};
    Decoder(){
        poll->setTimerType(Qt::PreciseTimer);
        connect(poll,&QTimer::timeout,this,[this]{pump();});
    }
    ~Decoder() override {stop();}
    bool take(Snapshot &s){
        QMutexLocker guard(&lock);
        if(!dirty)return false;
        s=output;dirty=false;return true;
    }
    void open(unsigned gen,const QString &path,bool video){
        if(gen!=requested.load())return;
        stop();state={};state.generation=gen;file=path;
        if(path.isEmpty()){publish();return;}
        QFileInfo info(path);
        if(!info.isFile()||info.isSymLink()||!info.isReadable()){error("文件不存在或不可读");return;}
        if(!video){
            QImageReader reader(path);reader.setAutoTransform(true);
            state.frame=reader.read();
            if(state.frame.isNull()){error("照片无法打开，请检查文件是否完整");return;}
            state.original=state.frame.size();publish();return;
        }
        if(!probe()){error("请使用完整的 H.264 或 H.265 MKV 录像");return;}
        if(!gst_init_check(nullptr,nullptr,nullptr)){error("本机视频解码服务不可用");return;}
        target=state.original;
        if(target.width()>1280||target.height()>960)target.scale(1280,960,Qt::KeepAspectRatio);
        target.setWidth(qMax(2,target.width()&~1));
        target.setHeight(qMax(2,target.height()&~1));
        if(qEnvironmentVariable("IPC_PREVIEW_SOFTWARE")=="1"){
            if(!start(false))error("软件解码不可用");
        }else if(!start(true))fallback();
    }
    void seek(int ms){
        if(!pipe)return;
        if(state.duration>0)ms=qBound(0,ms,qMax(0,state.duration-50));
        if(!gst_element_seek_simple(pipe,GST_FORMAT_TIME,
              GstSeekFlags(GST_SEEK_FLAG_FLUSH|GST_SEEK_FLAG_ACCURATE),gint64(ms)*GST_MSECOND)){
            if(hardware){state.position=ms;fallback();return;}
            error("当前录像无法定位，请重新打开");return;
        }
        state.ended=false;state.position=ms;received=false;
        pending.restart();poll->start(16);publish();
    }
    void toggle(){
        if(!pipe)return;
        if(state.ended){seek(0);if(!pipe)return;}
        state.paused=!state.paused;
        if(gst_element_set_state(pipe,state.paused?GST_STATE_PAUSED:GST_STATE_PLAYING)==GST_STATE_CHANGE_FAILURE){
            fallback();return;
        }
        pending.restart();poll->start(16);publish();
    }
};

class Canvas final : public QWidget {
    QImage image;
    QString hint;
    qreal zoom=0;
    QPointF origin,drag;
    qreal scale() const {
        return zoom>0?zoom:qMin(qreal(width())/image.width(),qreal(height())/image.height());
    }
    void clamp(){
        if(image.isNull())return;
        auto r=scale();
        qreal dx=qMax(0.,(image.width()*r-width())/2),dy=qMax(0.,(image.height()*r-height())/2);
        origin={qBound(-dx,origin.x(),dx),qBound(-dy,origin.y(),dy)};
    }
public:
    bool photo=false;
    Canvas(){
        setObjectName("libraryView");setMinimumSize(280,175);
        setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Expanding);
    }
    void reset(const QString &msg){
        hint=msg;image={};photo=false;fit();setProperty("ready",false);
    }
    void display(const QImage &frame,bool still){
        if(frame.cacheKey()==image.cacheKey())return;
        image=frame;photo=still;setProperty("ready",true);update();
    }
    void fit(bool actual=false){zoom=actual?1.:0.;origin={};update();}
protected:
    void paintEvent(QPaintEvent *) override{
        QPainter p(this);p.setRenderHint(QPainter::Antialiasing);
        QPainterPath path;path.addRoundedRect(rect(),10,10);p.setClipPath(path);
        p.fillRect(rect(),QColor("#0c1523"));
        if(image.isNull()){
            p.setPen(QColor("#c1d3e7"));
            p.drawText(rect().adjusted(18,18,-18,-18),Qt::AlignCenter|Qt::TextWordWrap,hint);
            return;
        }
        clamp();
        auto sz=QSizeF(image.size())*scale();
        QRectF area(QPointF(),sz);area.moveCenter(QRectF(rect()).center()+origin);
        p.setRenderHint(QPainter::SmoothPixmapTransform);p.drawImage(area,image);
    }
    void wheelEvent(QWheelEvent *e) override{
        if(!photo||!e->angleDelta().y())return;
        qreal old=scale();
        zoom=qBound(.025,old*(e->angleDelta().y()>0?1.2:1./1.2),8.);
        auto point=e->position()-QRectF(rect()).center();
        origin=point-(point-origin)*(zoom/old);clamp();update();e->accept();
    }
    void mousePressEvent(QMouseEvent *e) override{drag=e->position();}
    void mouseMoveEvent(QMouseEvent *e) override{
        if(!photo||!(e->buttons()&Qt::LeftButton))return;
        origin+=e->position()-drag;drag=e->position();clamp();update();
    }
    void mouseDoubleClickEvent(QMouseEvent *) override{if(photo)fit(zoom==0);}
};


struct Entry { QFileInfo file; qint64 when; bool video; };

qint64 captureTime(const QFileInfo &file){
    // Recorder paths contain the UTC start time to the microsecond. mtime
    // alone would incorrectly place long recordings after later snapshots.
    static const QRegularExpression stamp(R"(^(\d{8}T\d{6})_(\d{6})Z$)");
    const auto m=stamp.match(file.completeBaseName());
    if(m.hasMatch()){
        auto dt=QDateTime::fromString(m.captured(1),"yyyyMMdd'T'HHmmss");
        dt.setTimeSpec(Qt::UTC);
        if(dt.isValid())return dt.toMSecsSinceEpoch()*1000+m.captured(2).toInt();
    }
    return file.lastModified().toMSecsSinceEpoch()*1000;
}

QString timeText(int ms){
    auto part=[](int n){return QString::number(n).rightJustified(2,'0');};
    int t=ms/1000;
    return (t>=3600?part(t/3600)+":":QString())+part(t/60%60)+":"+part(t%60);
}

class Library final : public QDialog {
    const QString root;
    QVector<Entry> entries;
    QThread thread;
    Decoder *worker=new Decoder;
    unsigned gen=0;
    int current=-1;
    QTableWidget *table=new QTableWidget(0,2);
    QTabBar *tabs=new QTabBar;
    Canvas *canvas=new Canvas;
    QSlider *seek=new QSlider(Qt::Horizontal);
    QPushButton *play=button("libraryPlay","播放","play","primary");
    QPushButton *folder=button("open","打开文件夹","folder");
    QLabel *status=textLabel("","muted"), *counter=textLabel("","muted");
    QLabel *duration=textLabel("","muted");
    QWidget *transport=new QWidget, *photos=new QWidget;
    QString path;
    void choose(int n){
        if(n==current && n>=0 && canvas->property("ready").toBool())return;
        current=n;++gen;worker->requested=gen;
        QSignalBlocker noSeek(seek);
        play->setEnabled(false);seek->setEnabled(false);seek->setValue(0);
        duration->setText("00:00 / 00:00");
        bool video=n>=0&&entries[n].video;
        transport->setVisible(video);photos->setVisible(n>=0&&!video);
        path=n>=0?entries[n].file.absoluteFilePath():QString();
        status->setText(n>=0?"正在打开…":"");
        canvas->reset(n>=0?"正在打开…":entries.isEmpty()?"暂无已保存的影像":"单击左侧照片或录像即可回放");
        auto dir=n>=0?entries[n].file.absolutePath():tabs->currentIndex()==2?root+"/videos":
                 tabs->currentIndex()==1?root+"/photos":root;
        folder->setEnabled(QDir(dir).exists());folder->setProperty("folder",dir);
        QMetaObject::invokeMethod(worker,[d=worker,g=gen,p=path,video]{d->open(g,p,video);});
    }
    void refresh(){
        int tab=tabs->currentIndex();
        entries.clear();
        for(int v=0;v<=1;++v){
            if(tab!=0 && tab!=v+1)continue;
            QDir dir(root+(v?"/videos":"/photos"));
            auto files=dir.entryInfoList(v?QStringList{"*.mkv"}:QStringList{"*.jpg","*.jpeg","*.png"},
                                         QDir::Files|QDir::NoSymLinks,QDir::Unsorted);
            for(const auto &f:files)entries.append({f,captureTime(f),bool(v)});
        }
        std::sort(entries.begin(),entries.end(),[](const Entry &a,const Entry &b){
            return a.when!=b.when?a.when>b.when:a.file.fileName()<b.file.fileName();
        });
        QSignalBlocker noChange(table);
        table->setRowCount(0);table->setRowCount(entries.size());
        const QIcon photo=glyph("photo",QColor("#087c81")),video=glyph("video");
        for(int i=0;i<entries.size();++i){
            const auto &e=entries[i];
            auto *name=new QTableWidgetItem(e.video?video:photo,e.file.fileName());
            name->setData(Qt::UserRole,e.file.absoluteFilePath());
            name->setToolTip(e.file.fileName()+"\n"+QLocale().formattedDataSize(e.file.size()));
            auto when=QDateTime::fromMSecsSinceEpoch(e.when/1000);
            table->setItem(i,0,name);table->setItem(i,1,new QTableWidgetItem(when.toString("yyyy-MM-dd HH:mm:ss")));
        }
        counter->setText(QString("%1 项，最新在前").arg(entries.size()));
        choose(-1);
    }
    void updateView(){
        if(current<0)return;
        Snapshot s;if(!worker->take(s)||s.generation!=gen)return;
        if(!s.message.isEmpty()){
            if(status->text()!=s.message){
                canvas->reset(s.message);status->setText(s.message);
                play->setEnabled(false);seek->setEnabled(false);
            }
            return;
        }
        if(s.frame.isNull())return;
        const auto &entry=entries[current];
        canvas->display(s.frame,!entry.video);
        QString info=QString("%1 × %2    %3    %4").arg(s.original.width()).arg(s.original.height())
                         .arg(QLocale().formattedDataSize(entry.file.size()),s.decoder);
        status->setText(info);status->setToolTip(path);
        if(!entry.video)return;
        QString action=s.ended?"重播":s.paused?"播放":"暂停";
        if(action!=play->text()){
            play->setText(action);play->setIcon(action=="暂停"?QIcon():glyph("play",Qt::white));
        }
        play->setEnabled(true);
        seek->setEnabled(s.duration>0);
        if(!seek->isSliderDown()){
            QSignalBlocker noSeek(seek);
            seek->setMaximum(s.duration);seek->setValue(s.position);
            duration->setText(timeText(s.position)+" / "+(s.duration?timeText(s.duration):"--:--"));
        }
    }
public:
    Library(const QString &base,QWidget *parent):QDialog(parent),root(base){
        setWindowTitle("影像库");resize(QSize(1130,650).boundedTo(screen()->availableGeometry().size()-QSize(24,55)));
        auto *outer=new QVBoxLayout(this);
        outer->setContentsMargins(16,12,16,14);outer->setSpacing(12);
        auto *head=new QHBoxLayout;
        tabs->setObjectName("libraryTabs");tabs->addTab("全部");tabs->addTab("照片");tabs->addTab("录像");tabs->setExpanding(false);
        auto *reload=button("libraryRefresh","刷新","refresh","tool");
        head->addWidget(tabs);head->addSpacing(12);head->addWidget(counter);head->addStretch();
        head->addWidget(reload);head->addWidget(folder);outer->addLayout(head);
        auto *split=new QSplitter(Qt::Horizontal);
        table->setObjectName("files");table->setShowGrid(false);table->setMinimumWidth(268);
        table->setHorizontalHeaderLabels({"文件名","拍摄时间"});
        table->verticalHeader()->hide();table->verticalHeader()->setDefaultSectionSize(41);
        table->horizontalHeader()->setSectionResizeMode(0,QHeaderView::Stretch);
        table->setColumnWidth(1,166);table->setTextElideMode(Qt::ElideMiddle);
        table->setEditTriggers(QAbstractItemView::NoEditTriggers);
        table->setSelectionMode(QAbstractItemView::SingleSelection);
        table->setSelectionBehavior(QAbstractItemView::SelectRows);
        table->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        auto *right=new QWidget;
        auto *display=new QVBoxLayout(right);display->setContentsMargins(0,0,0,0);
        display->addWidget(canvas,1);
        status->setObjectName("libraryStatus");status->setMinimumWidth(0);
        status->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        display->addWidget(status);
        auto *control=new QHBoxLayout(transport);control->setContentsMargins(0,0,0,0);
        play->setAutoDefault(false);play->setMinimumWidth(80);
        seek->setObjectName("librarySeek");seek->setTracking(false);seek->setSingleStep(1000);seek->setPageStep(5000);
        control->addWidget(play);control->addWidget(seek,1);control->addWidget(duration);display->addWidget(transport);
        auto *pic=new QHBoxLayout(photos);pic->setContentsMargins(0,0,0,0);
        auto *fit=button("libraryFit","适应窗口"), *actual=button("libraryActual","原始大小");
        pic->addWidget(textLabel("滚轮缩放，拖动平移","muted"));pic->addStretch();pic->addWidget(fit);pic->addWidget(actual);
        display->addWidget(photos);
        split->addWidget(table);split->addWidget(right);split->setHandleWidth(12);
        split->setChildrenCollapsible(false);split->setSizes({qMin(432,width()*43/100),655});
        split->setStretchFactor(1,1);
        outer->addWidget(split,1);

        worker->moveToThread(&thread);connect(&thread,&QThread::finished,worker,&QObject::deleteLater);
        thread.start();
        connect(tabs,&QTabBar::currentChanged,this,[this]{refresh();});
        connect(reload,&QPushButton::clicked,this,[this]{refresh();});
        connect(folder,&QPushButton::clicked,this,[this]{
            if(!QDesktopServices::openUrl(QUrl::fromLocalFile(folder->property("folder").toString())))
                QMessageBox::information(this,"影像库","未找到可用的文件管理器。");
        });
        connect(table,&QTableWidget::currentCellChanged,this,[this](int n){if(n>=0)choose(n);});
        connect(table,&QTableWidget::cellClicked,this,[this](int n){
            if(current!=n||(!canvas->property("ready").toBool()&&status->text()!="正在打开…"))choose(n);
        });
        connect(fit,&QPushButton::clicked,this,[this]{canvas->fit();});
        connect(actual,&QPushButton::clicked,this,[this]{canvas->fit(true);});
        connect(play,&QPushButton::clicked,worker,&Decoder::toggle);
        connect(seek,&QSlider::valueChanged,worker,&Decoder::seek);
        connect(seek,&QSlider::sliderMoved,this,[this](int n){
            duration->setText(timeText(n)+" / "+timeText(seek->maximum()));
        });
        auto *timer=new QTimer(this);
        connect(timer,&QTimer::timeout,this,[this]{updateView();});
        timer->start(25);
        refresh();
    }
    ~Library() override {thread.quit();thread.wait();}
};
}

void Studio::showLibrary()
{
    cancelLens();release();
    Library dlg(root,this);dlg.exec();
}
