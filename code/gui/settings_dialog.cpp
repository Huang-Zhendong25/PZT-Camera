#include "settings_dialog.h"

#include <QComboBox>
#include <QDialog>
#include <QFormLayout>
#include <QLabel>
#include <QMessageBox>
#include <QProcess>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollArea>
#include <QSpinBox>
#include <QTabBar>
#include <QTimer>
#include <QVBoxLayout>

namespace {
struct Field {
    QString key, title;
    int minimum = 0;
    int maximum = 255;
    QStringList choices;
    Field(QString k, QString name, int lo = 0, int hi = 255, QStringList options = {})
        : key(k), title(name), minimum(lo), maximum(hi), choices(options) {}
};

struct Editor {
    QString key, title, original;
    QSpinBox *number = nullptr;
    QComboBox *choice = nullptr;
    QString value() const {
        return number ? QString::number(number->value()) : choice->currentData().toString();
    }
    QString name() const {
        return number ? number->text() : choice->currentText();
    }
};

class SettingsDialog final : public QDialog {
    const QString exe;
    const bool readOnly;
    QProcess task;
    QTimer watchdog;
    QTabBar *tabs = new QTabBar;
    QScrollArea *view = new QScrollArea;
    QLabel *message = new QLabel;
    QPushButton *reload = new QPushButton("重新读取");
    QPushButton *apply = new QPushButton;
    QPushButton *leave = new QPushButton("关闭");
    const QStringList sections{"","photo","main","sub","image"};
    QLabel *deviceInfo = nullptr, *clockInfo = nullptr, *tempInfo = nullptr;
    QList<Editor> editors;
    QStringList active;
    bool busy = false, writing = false, closing = false;
    bool clockValid = false, timedOut = false;
    QStringList warnings;

    static QLabel *plain(const QString &text) {
        auto *label = new QLabel(text);
        label->setTextFormat(Qt::PlainText);
        label->setWordWrap(true);
        label->setTextInteractionFlags(Qt::TextSelectableByMouse);
        return label;
    }

    void note(const QString &text, bool error = false) {
        message->setText(text.left(180));
        message->setToolTip(text);
        message->setStyleSheet(error ? "color:#af3333;" : "color:#506478;");
    }

    void updateButtons() {
        tabs->setEnabled(!busy);
        reload->setEnabled(!busy);
        view->setEnabled(!busy);
        leave->setEnabled(!(busy && writing));
        bool dirty = false;
        for (const auto &field : editors)
            if (field.value() != field.original) dirty = true;
        apply->setEnabled(!busy && !readOnly && (tabs->currentIndex() == 0 ? clockValid : dirty));
    }

    QFormLayout *newForm() {
        editors.clear();
        auto *panel = new QWidget;
        panel->setObjectName("formPanel");
        auto *form = new QFormLayout(panel);
        form->setContentsMargins(24,18,24,18);
        form->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        form->setFormAlignment(Qt::AlignTop);
        form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        form->setHorizontalSpacing(32);
        form->setVerticalSpacing(11);
        view->setWidget(panel);
        return form;
    }

    void run(const QStringList &args, bool write = false) {
        active = args;
        writing = write;
        busy = true;
        timedOut = false;
        updateButtons();
        note(write ? "正在写入并回读，请勿关闭窗口…" : "正在读取相机数据…");
        watchdog.start(write ? 40000 : 23000);
        task.start(exe, args, QIODevice::ReadOnly);
    }

    void refresh() {
        if (busy) return;
        warnings.clear();
        int page = tabs->currentIndex();
        auto *form = newForm();
        apply->setText(page == 0 ? "同步主机时间" : "应用更改");
        if (page == 0) {
            clockValid = false;
            form->addRow("设备信息", deviceInfo = plain("读取中…"));
            form->addRow("时间快照", clockInfo = plain("等待查询"));
            form->addRow("设备温度", tempInfo = plain("等待查询"));
            run({"info"});
        } else {
            form->addRow(plain("正在读取支持的参数…"));
            run({"config",sections[page]});
        }
    }

    // CLI 仅输出设备提供的字段。未提供的选项不显示，也不参与写入。
    void render(const QString &text) {
        auto *form = newForm();
        const int page = tabs->currentIndex();
        const QString body = text.section("设备已应答，正在回读参数。",-1);
        QMap<QString, QString> values;
        static const QRegularExpression pairs(R"(\b([a-z_]+)=(-?\d+(?:x\d+)?))");
        auto match = pairs.globalMatch(body);
        while (match.hasNext()) {
            auto result = match.next();
            values[result.captured(1)] = result.captured(2);
        }
        if (page != 4) {
            const int expected[] = {-1,255,0,1};
            if (values.value("channel") != QString::number(expected[page])) {
                form->addRow(plain("返回的参数通道不匹配，请重新读取。"));
                return;
            }
            QString current = values.value("size");
            QString sizes = body.section("可选分辨率",1,1).section('\n',0,0);
            static const QRegularExpression validSize(R"(\b[1-9]\d*x[1-9]\d*\b)");
            auto options = validSize.globalMatch(sizes);
            auto *box = new QComboBox;
            while (options.hasNext()) {
                QString size = options.next().captured(0);
                if (box->findData(size) < 0) box->addItem(size, size);
            }
            if (box->findData(current) < 0) box->insertItem(0,current,current);
            box->setCurrentIndex(box->findData(current));
            box->setEnabled(!readOnly && box->count() > 1 && validSize.match(current).hasMatch());
            box->setObjectName("size");
            form->addRow("分辨率",box);
            editors.append(Editor{"size","分辨率",current,nullptr,box});
            connect(box,&QComboBox::currentIndexChanged,this,[this]{updateButtons();});
        }

        QList<Field> fields;
        if (page == 1) fields = {{"quality","质量等级",0,5}};
        else if (page == 4) fields = {
            {"brightness","亮度"},{"contrast","对比度"},{"sharpness","锐度"},
            {"saturation","饱和度"},{"hue","色调"},{"gamma","伽马"},
            {"ae","曝光模式",0,1,{"自动","手动"}},{"awb","白平衡",0,1,{"自动","手动"}}};
        else fields = {
            {"fps","帧率（帧/秒）",1,qMin(240,values.value("max_fps").toInt())},
            {"bitrate","码率（kbps）",1,1000000},{"gop","关键帧间隔（帧）",1,65535},
            {"rc","码率控制",0,1,{"可变码率","固定码率"}},
            {"profile","编码档次",0,2,{"Baseline","Main","High"}},
            {"codec","视频编码",1,6,{"H.264","","MJPEG","","H.265","H.265+"}}};
        for (const auto &f : fields) {
            if (!values.contains(f.key)) continue;
            QString original = values.value(f.key);
            bool ok = false;
            int v = original.toInt(&ok);
            if (!ok || v < f.minimum || v > f.maximum ||
                (!f.choices.isEmpty() && f.choices.value(v - f.minimum).isEmpty())) {
                form->addRow(f.title,plain(original + "（只读）"));
                continue;
            }
            if (f.choices.isEmpty()) {
                auto *spin = new QSpinBox;
                spin->setObjectName(f.key);
                spin->setRange(f.minimum,f.maximum);
                spin->setValue(v);
                spin->setEnabled(!readOnly);
                spin->setToolTip(QString("允许范围 %1 – %2").arg(f.minimum).arg(f.maximum));
                form->addRow(f.title,spin);
                editors.append(Editor{f.key,f.title,original,spin,nullptr});
                connect(spin,&QSpinBox::valueChanged,this,[this]{updateButtons();});
            } else {
                auto *box = new QComboBox;
                box->setObjectName(f.key);
                for (int i = 0; i < f.choices.size(); ++i)
                    if (!f.choices[i].isEmpty()) box->addItem(f.choices[i],QString::number(i+f.minimum));
                box->setCurrentIndex(box->findData(original));
                box->setEnabled(!readOnly);
                form->addRow(f.title,box);
                editors.append(Editor{f.key,f.title,original,nullptr,box});
                connect(box,&QComboBox::currentIndexChanged,this,[this]{updateButtons();});
            }
        }
        if (editors.isEmpty()) form->addRow(plain("该通道没有可编辑的参数。"));
    }

    void complete(bool ok) {
        if (!busy) return;
        busy = false;
        watchdog.stop();
        const QString out = QString::fromUtf8(task.readAllStandardOutput()).trimmed();
        QString err = QString::fromUtf8(task.readAllStandardError()).trimmed();
        if (closing) { QDialog::done(Rejected); return; }
        if (timedOut) {
            ok = false;
            err = "请求超时";
        }
        if (err.isEmpty()) err = task.error() == QProcess::FailedToStart
            ? "无法启动设备控制程序" : "相机未返回有效数据";
        if (tabs->currentIndex() == 0) {
            QString key = active.first();
            if (!ok) warnings << err;
            if (key == "info") {
                deviceInfo->setText(ok ? out : "未能读取设备信息");
                if (ok) { run({"time"}); return; }
                clockInfo->setText("未查询");
                tempInfo->setText("未查询");
            } else if (key == "time") {
                clockValid = ok && out.contains("UTC+8");
                clockInfo->setText(clockValid ? out : "未能确认相机时间");
                if (!writing) { run({"temp"}); return; }
            } else {
                static const QRegularExpression temp(R"(temp=([-+0-9.eE]+))");
                auto m = temp.match(out);
                tempInfo->setText(ok && m.hasMatch() ? m.captured(1)+" °C" : "未能读取温度");
            }
        } else if (ok) {
            render(out);
        } else {
            warnings << err;
            newForm()->addRow(plain("请检查相机连接后重新读取。"));
        }
        if (!warnings.isEmpty()) {
            note((writing ? "写入结果未确认，请重新读取。\n" : "") + warnings.join("\n"),true);
        } else if (writing) note("已写入并回读确认。");
        else if (readOnly) note("当前为只读模式，停止视频任务后可修改。");
        else note(tabs->currentIndex() == 0 ? "时间和温度为读取时的值。"
                                           : "仅提交更改项。切换页面或重新读取会放弃未提交的更改。");
        updateButtons();
    }

    void commit() {
        if (readOnly || busy) return;
        int page = tabs->currentIndex();
        QStringList args;
        QString prompt;
        if (page == 0) {
            if (!clockValid) return;
            args = {"time","sync","--apply"};
            prompt = "将相机切换到手动校时模式并同步 EC-I3588J 的时间？请先确认主机时钟正确。";
        } else {
            args = {"config",sections[page]};
            QStringList changes;
            for (const auto &f : editors) {
                if (f.value() == f.original) continue;
                args << f.key + "=" + f.value();
                changes << f.title + "  →  " + f.name();
            }
            if (changes.isEmpty()) return;
            args << "--apply";
            prompt = "确认修改" + tabs->tabText(page) + "参数？\n\n" + changes.join("\n");
            if (page != 4) prompt += "\n\n部分参数可能使相机重启，或需要重启才能生效。";
        }
        if (QMessageBox::question(this,"确认写入相机",prompt,QMessageBox::Yes | QMessageBox::No,
                                  QMessageBox::No) != QMessageBox::Yes) return;
        warnings.clear();
        run(args,true);
    }

    void done(int result) override {
        if (!busy) { QDialog::done(result); return; }
        if (writing) { note("正在写入并核对设备应答，请稍候。"); return; }
        closing = true;
        task.kill(); // 仅取消本对话框发起的只读查询
    }

public:
    SettingsDialog(QWidget *parent, const QString &path, bool locked)
        : QDialog(parent), exe(path), readOnly(locked) {
        setObjectName("cameraSettings");
        setWindowTitle("相机设置");
        resize(660,620);
        setStyleSheet(
            "QDialog#cameraSettings{background:#f4f6fa;color:#172337;}"
            "QWidget#formPanel{background:white;}"
            "QWidget#formPanel QLabel{background:transparent;color:#172337;}"
            "QScrollArea{background:white;border:1px solid #dce3eb;border-radius:8px;}"
            "QTabBar::tab{background:#f4f6fa;color:#4c5e73;padding:11px 14px;"
            "border-bottom:2px solid #dce3eb;}"
            "QTabBar::tab:selected{color:#087c81;font-weight:bold;border-bottom:2px solid #087c81;}"
        );
        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(22,18,22,18);
        layout->setSpacing(12);
        for (auto title : {"设备与时间","拍照","主码流","辅码流","图像"}) tabs->addTab(title);
        tabs->setExpanding(true);
        layout->addWidget(tabs);
        view->setWidgetResizable(true);
        layout->addWidget(view,1);
        message->setTextFormat(Qt::PlainText);
        message->setWordWrap(true);
        message->setMaximumHeight(68);
        layout->addWidget(message);
        auto *bar = new QHBoxLayout;
        bar->addWidget(reload);
        bar->addStretch();
        bar->addWidget(leave);
        apply->setProperty("role","primary");
        bar->addWidget(apply);
        layout->addLayout(bar);
        for (auto btn : {reload,leave,apply}) btn->setAutoDefault(false);
        connect(reload,&QPushButton::clicked,this,[this]{refresh();});
        connect(leave,&QPushButton::clicked,this,&QDialog::reject);
        connect(apply,&QPushButton::clicked,this,[this]{commit();});
        connect(tabs,&QTabBar::currentChanged,this,[this]{refresh();});
        connect(&task,&QProcess::finished,this,[this](int code, QProcess::ExitStatus state){
            complete(state == QProcess::NormalExit && code == 0);
        });
        connect(&task,&QProcess::errorOccurred,this,[this](QProcess::ProcessError err){
            if (err == QProcess::FailedToStart) complete(false);
        });
        watchdog.setSingleShot(true);
        connect(&watchdog,&QTimer::timeout,this,[this]{timedOut = true; task.kill();});
        refresh();
    }
};
}

void showSettings(QWidget *parent, const QString &ipcPath, bool readOnly)
{
    SettingsDialog dialog(parent,ipcPath,readOnly);
    dialog.exec();
}

