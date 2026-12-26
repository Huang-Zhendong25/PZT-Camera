#include "studio.h"

void Studio::showHelp()
{
    cancelLens();release();
    QDialog dialog(this);
    dialog.setObjectName("userGuide");
    dialog.setWindowTitle("使用帮助");
    dialog.resize(qMin(width()-24,830),qMin(height()-24,515));
    auto *outer=new QVBoxLayout(&dialog);
    outer->setContentsMargins(20,18,20,16);outer->setSpacing(14);
    auto *top=new QHBoxLayout;
    top->addWidget(textLabel("相机控制台使用帮助","title"));top->addStretch();
    top->addWidget(textLabel("F1  打开帮助     Esc  关闭","muted"));
    outer->addLayout(top);
    auto *row=new QHBoxLayout;
    auto *topics=new QListWidget;topics->setObjectName("topics");
    topics->setFixedWidth(164);topics->setFocusPolicy(Qt::StrongFocus);
    auto *pages=new QStackedWidget;
    row->setSpacing(12);row->addWidget(topics);row->addWidget(pages,1);
    outer->addLayout(row,1);
    auto add=[&](QString title,QString icon,QList<QPair<QString,QString>> items){
        auto *tab=new QListWidgetItem(glyph(icon),title,topics);
        tab->setSizeHint(QSize(142,45));
        auto *page=new QFrame;page->setObjectName("card");
        auto *v=new QVBoxLayout(page);v->setContentsMargins(20,14,20,16);v->setSpacing(5);
        for(const auto &item:items){
            v->addSpacing(5);
            v->addWidget(textLabel(item.first,"section"));
            auto *t=textLabel(item.second);t->setWordWrap(true);
            t->setTextInteractionFlags(Qt::TextSelectableByMouse);
            v->addWidget(t);
        }
        v->addStretch();
        auto *scroll=new QScrollArea;scroll->setWidgetResizable(true);
        scroll->setWidget(page);pages->addWidget(scroll);
    };
    add("开始使用","play",{
        {"连接相机","将相机接到主机 eth1 网口。右上角显示在线后，点击“开始预览”。重新接线后可点刷新。F11 切换全屏。"},
        {"拍照","点击“拍照”保存一张照片。录像时也可抓拍。底栏显示操作结果，点击“运行记录”可查看详细信息。"},
        {"独立云台","预览、拍照和调节镜头都不需要连接云台。需要改变拍摄方向时，再连接 USB 转 RS485 适配器。"}});
    add("镜头与对焦","focus",{
        {"变焦和手动聚焦","按住拉远、拉近或聚焦按钮调节，松开停止。切走窗口也会请求停止。按 Esc 取消正在执行的调节。"},
        {"自动聚焦","勾选后，预览开始、变焦或云台移动结束时会自动检查中心。连续移动结束并且画面稳定后再测焦。若细节已足够清楚，镜头会保持原位。"},
        {"点选目标","勾选后点击预览中的文字或轮廓，绿框为本轮测量区。灰度小窗显示局部细节和相对起点的评分变化。手动调节优先，按 Esc 可取消本轮。"},
        {"中心对焦","无需勾选也可单独运行一次。主码流测焦时请保持画面稳定。录像时改用高清抓拍测焦，速度可能较慢，测量图片不存盘。若已到搜索边界，请先手动粗调再点选。"},
        {"中止","按“停止镜头”可中断对焦。若未收到停止确认，检查网络及镜头状态，必要时在终端执行 ./ipc ptz stop。"}});
    add("录像与预览","video",{
        {"选择码流","主码流优先保留原始细节，辅码流适合节省空间。预览使用辅码流，录像清晰度以所选码流为准。"},
        {"指定时长或手动停止","时长设为 0 可手动停止，其他值按秒计时。看到红色 REC 后才开始计时。结束后在运行记录中确认已保存。"},
        {"在 Windows 查看","开始视频任务前勾选“同步网页预览”。用 VS Code 转发主机 8088 端口，在浏览器打开转发地址。仅在主机查看时可关闭该选项。"}});
    add("影像库","folder",{
        {"查找影像","点击顶部“影像库”。全部列表按时间从新到旧排列，也可只看照片或录像。正在写入的录像结束保存后才会列出。"},
        {"查看照片","单击列表中的照片即可查看。使用滚轮缩放，放大后按住鼠标拖动。双击可在原尺寸和适应窗口间切换。"},
        {"回放录像","单击录像即可播放。使用暂停、播放和时间轴定位，结束后可重播。需要复制原文件时使用打开文件夹。"}});
    add("设备与图像","settings",{
        {"读取与调整","停止预览和录像后打开“设备设置”。拖动滑块或在数字框精调。帧率按相机上报值限制，修改分辨率或编码后先应用并回读上限。"},
        {"图像参数","先检查曝光和白平衡，再调对比度、饱和度和锐度。逆光时可试宽动态或强光抑制，暗光时留意降噪造成的拖影。"},
        {"保存","核对更改后再应用，并查看回读值。各页以相机返回的字段为准。视频运行时只读。更改前建议记录原值，便于恢复。"}});
    add("独立云台","pad",{
        {"连接前确认","确认所选 USB 串口对应独立云台，转动区域没有障碍物，再点“连接”。串口参数为 9600 波特、8N1。"},
        {"按住移动","按住方向按钮或键盘方向键移动，松开、按空格或按 Esc 停止。间隔控制指令发送频率。输入框内的方向键用于编辑。"},
        {"断开","按 Ctrl+C 或点“断开”。先目视确认停止再拔线。停止镜头和停止云台各自独立。"}});
    add("常见问题","log",{
        {"显示未就绪","核对相机供电、eth1 网线与 IP 地址。终端可运行 ./ipc check。若提示需要密码，请在主机 code 目录执行 ./ipc passwd save。"},
        {"对焦效果不明显","确认预览流畅、目标不移动，选择有文字或明显轮廓的区域。纯色、逆光和视频延迟会影响结果。也可关闭自动聚焦后手动调节。"},
        {"找不到文件","检查底栏剩余空间及运行记录。照片保存在 photos，录像保存在 videos。网络中断可能只保留部分片段。"}});
    connect(topics,&QListWidget::currentRowChanged,pages,&QStackedWidget::setCurrentIndex);
    topics->setCurrentRow(0);
    auto *close=button("closeGuide","关闭",{},"primary");
    close->setMinimumWidth(80);connect(close,&QPushButton::clicked,&dialog,&QDialog::accept);
    outer->addWidget(close,0,Qt::AlignRight);
    dialog.exec();
}
