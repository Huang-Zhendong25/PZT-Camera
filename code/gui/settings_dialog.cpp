#include "settings_dialog.h"
#include "../image_fields.h"

#include <QSlider>
#include <QWheelEvent>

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
// 滚轮在设置页用于翻页，避免鼠标经过滑块、数字框和下拉框时误修改。
template<class T> class FormInput final : public T {
protected:
    void wheelEvent(QWheelEvent *event) override { event->ignore(); }
};

struct Editor {
    QString key, title, original;
    QSpinBox *number = nullptr;
    QComboBox *choice = nullptr;
    QWidget *row = nullptr;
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
    QPushButton *undo = new QPushButton("撤销更改");
    QPushButton *reload = new QPushButton("重新读取");
    QPushButton *apply = new QPushButton;
    QPushButton *leave = new QPushButton("关闭");
    const QStringList sections{"","photo","main","sub","image","advanced"};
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

    // 从属设置只在当前模式适用时提交，切回自动模式不会带上隐藏的手动改动。
    void updateModeFields() {
        if (tabs->currentIndex() < 4 || readOnly) return;
        QMap<QString, QString> mode;
        for (const auto &f : editors)
            if (f.choice) mode.insert(f.key,f.value());
        const bool manual = mode["gain"] == "1";
        for (const auto &f : editors) {
            const auto &k = f.key;
            bool enabled = true;
            if (k == "exposure") enabled = mode["ae"] == "1";
            else if (k == "max_exposure" || k == "ae_priority") enabled = mode["ae"] == "0";
            else if (k == "awb_scene") enabled = mode["awb"] == "0";
            else if (k == "red" || k == "green" || k == "blue") enabled = mode["awb"] == "1";
            else if (k == "max_again" || k == "max_dgain") enabled = mode["gain"] == "0";
            else if (k == "again_en" || k == "dgain_en") enabled = manual;
            else if (k == "again" || k == "dgain") enabled = manual && mode[k+"_en"] == "1";
            else if (k.startsWith("ldc_")) enabled = mode["ldc"] == "1";
            else continue;
            f.row->setEnabled(enabled && !f.row->property("unsupported").toBool());
        }
    }

    void restoreEdits() {
        for (const auto &f : editors) {
            if (f.number) f.number->setValue(f.original.toInt());
            else f.choice->setCurrentIndex(f.choice->findData(f.original));
        }
        note("已恢复本页读取值，相机设置未变。");
        updateButtons();
    }

    void updateButtons() {
        tabs->setEnabled(!busy);
        reload->setEnabled(!busy);
        view->setEnabled(!busy);
        leave->setEnabled(!(busy && writing));
        updateModeFields();
        bool dirty = false, any = false;
        for (const auto &field : editors) {
            if (field.value() == field.original) continue;
            any = true;
            if (field.row->isEnabled()) dirty = true;
        }
        undo->setVisible(!readOnly && tabs->currentIndex() != 0);
        undo->setEnabled(!busy && any);
        apply->setEnabled(!busy && !readOnly && (tabs->currentIndex() == 0 ? clockValid : dirty));
    }

    QFormLayout *newForm() {
        editors.clear();
        auto *panel = new QWidget;
        panel->setObjectName("formPanel");
        auto *form = new QFormLayout(panel);
        form->setSizeConstraint(QLayout::SetMinimumSize);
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

    // 连续量可精确键入，也可粗调。码率和 GOP 初始覆盖常用区间，
    // 数字框仍保留 CLI 完整范围，输入较大的值时滑块自动扩展。
    void addNumber(QFormLayout *form, const QString &key, const QString &title,
                   int value, int lo, int hi) {
        auto *row = new QWidget;
        auto *layout = new QHBoxLayout(row);
        layout->setContentsMargins(0,0,0,0);
        layout->setSpacing(16);
        auto *slider = new FormInput<QSlider>;
        slider->setOrientation(Qt::Horizontal);
        slider->setObjectName(key + "_slider");
        slider->setAccessibleName(title);
        int right = hi;
        if (key == "bitrate") right = qBound(value,16384,hi);
        else if (key == "gop") right = qBound(value,300,hi);
        slider->setRange(lo,right);
        slider->setPageStep(qMax(1,(right-lo)/16));
        slider->setValue(value);
        slider->setMinimumHeight(28);
        auto *spin = new FormInput<QSpinBox>;
        spin->setObjectName(key);
        spin->setAccessibleName(title);
        spin->setRange(lo,hi);
        spin->setValue(value);
        spin->setFixedWidth(116);
        spin->setAlignment(Qt::AlignCenter);
        QString hint = QString("输入范围 %1 – %2，读取值 %3").arg(lo).arg(hi).arg(value);
        if (key == "bitrate" || key == "gop")
            hint += "\n输入更大的数值会扩展滑块范围，实际支持范围取决于相机。";
        row->setToolTip(hint);
        row->setEnabled(!readOnly);
        layout->addWidget(slider,1);
        layout->addWidget(spin);
        form->addRow(title,row);
        editors.append(Editor{key,title,QString::number(value),spin,nullptr,row});
        connect(slider,&QSlider::valueChanged,spin,&QSpinBox::setValue);
        connect(spin,&QSpinBox::valueChanged,this,[this,slider](int v) {
            if (v > slider->maximum()) {
                slider->setMaximum(v);
                slider->setPageStep(qMax(1,(v-slider->minimum())/16));
            }
            slider->setValue(v);
            updateButtons();
        });
    }

    void addChoice(QFormLayout *form, const QString &key, const QString &title,
                   const QString &original, QComboBox *box) {
        int at = box->findData(original);
        if (at < 0) {
            box->insertItem(0,original + "（只读）",original);
            box->setProperty("unsupported",true);
            at = 0;
        }
        box->setObjectName(key);
        box->setCurrentIndex(at);
        box->setEnabled(!readOnly && box->count()>1 && !box->property("unsupported").toBool());
        form->addRow(title,box);
        editors.append(Editor{key,title,original,nullptr,box,box});
        connect(box,&QComboBox::currentIndexChanged,this,[this]{updateButtons();});
    }

    void heading(QFormLayout *form, const QString &title) {
        auto *label = new QLabel(title);
        label->setObjectName("imageSection");
        form->addRow(label);
    }

    // CLI 仅输出设备提供的字段。未提供的选项不显示，也不参与写入。
    void render(const QString &text) {
        auto *form = newForm();
        const int page = tabs->currentIndex();
        const QString body = text.section("设备已应答，正在回读参数。",-1);
        QMap<QString, QString> values;
        static const QRegularExpression pairs(R"(\b([a-z_][a-z_0-9]*)=(-?\d+(?:x\d+)?))");
        auto match = pairs.globalMatch(body);
        while (match.hasNext()) {
            auto result = match.next();
            values[result.captured(1)] = result.captured(2);
        }
        if (page < 4) {
            const int expected[] = {-1,255,0,1};
            if (values.value("channel") != QString::number(expected[page])) {
                form->addRow(plain("返回的参数通道不匹配，请重新读取。"));
                return;
            }
            QString current = values.value("size");
            QString sizes = body.section("可选分辨率",1,1).section('\n',0,0);
            static const QRegularExpression validSize(R"(\b[1-9]\d*x[1-9]\d*\b)");
            auto options = validSize.globalMatch(sizes);
            auto *box = new FormInput<QComboBox>;
            while (options.hasNext()) {
                QString size = options.next().captured(0);
                if (box->findData(size) < 0) box->addItem(size, size);
            }
            if (!validSize.match(current).hasMatch()) {
                delete box;
                form->addRow("分辨率",plain("未能读取有效尺寸"));
            } else {
                addChoice(form,"size","分辨率",current,box);
            }
        }
        const param *table = page == 1 ? photo : page == 4 ? image : page == 5 ? advanced : video;
        QString group, shown;
        for (const param *p = table; p->arg; ++p) {
            const QString key = p->arg, title = p->title;
            if (page == 4) {
                if (p == table) group = "基础画质";
                if (key == "ae") group = "曝光";
                if (key == "awb") group = "白平衡";
                if (key == "gain") group = "增益";
                if (key == "defog") group = "画面增强";
            } else if (page == 5) {
                if (p == table) group = "明暗与降噪";
                if (key == "mirror") group = "画面方向与校正";
            }
            if (!values.contains(key)) continue;
            if (shown != group) {
                heading(form,group);
                shown = group;
            }
            const QString original = values.value(key);
            const int hi = key == "fps" ? values.value("max_fps").toInt() : p->high;
            bool ok = false;
            int v = original.toInt(&ok);
            if (!ok || v < p->low || v > hi) {
                form->addRow(title,plain(original + "（只读）"));
            } else if (key == "exposure" || key == "max_exposure") {
                auto *box = new FormInput<QComboBox>;
                for (const int *step = shutter_steps; *step; ++step)
                    box->addItem(*step == 1 ? QString("1 秒") : QString("1/%1 秒").arg(*step),
                                 QString::number(*step));
                addChoice(form,key,title,original,box);
            } else if (*p->choices) {
                auto *box = new FormInput<QComboBox>;
                const auto choices = QString::fromUtf8(p->choices).split('|');
                for (int i = 0; i < choices.size(); ++i)
                    if (!choices[i].isEmpty()) box->addItem(choices[i],QString::number(i+p->low));
                addChoice(form,key,title,original,box);
            } else {
                addNumber(form,key,title,v,p->low,hi);
            }
            if (key == "fps") {
                auto *limit = plain(hi >= p->low && ok && v >= p->low && v <= hi
                    ? QString("相机上报上限 %1 帧/秒。更改分辨率或编码后，请以回读值为准。").arg(hi)
                    : QString("相机未返回有效帧率范围，当前帧率只读。"));
                limit->setObjectName("fpsLimit");
                limit->setProperty("role","muted");
                form->addRow("",limit);
            }
        }
        if (editors.isEmpty()) form->addRow(plain("该通道没有可编辑的参数。"));
        // 异步填入长表单后提示滚动区域重新计算内容高度，避免输入框被挤压。
        form->activate();
        view->widget()->setMinimumHeight(form->sizeHint().height());
        view->ensureVisible(0,0);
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
                                           : "仅提交更改项。切页或重新读取会放弃未提交的更改。");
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
                if (!f.row->isEnabled() || f.value() == f.original) continue;
                args << f.key + "=" + f.value();
                const QString old = f.choice ? f.choice->itemText(f.choice->findData(f.original)) : f.original;
                changes << f.title + "    " + old + "  →  " + f.name();
            }
            if (changes.isEmpty()) return;
            args << "--apply";
            prompt = "确认修改" + tabs->tabText(page) + "参数？\n\n" + changes.join("\n");
            if (page < 4) prompt += "\n\n部分参数可能使相机重启，或需要重启才能生效。";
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
        resize(710,650);
        setStyleSheet(
            "QDialog#cameraSettings{background:#f4f6fa;color:#172337;}"
            "QWidget#formPanel{background:white;}"
            "QWidget#formPanel QLabel{background:transparent;color:#172337;}"
            "QScrollArea{background:white;border:1px solid #dce3eb;border-radius:8px;}"
            "QTabBar::tab{background:#f4f6fa;color:#4c5e73;padding:11px 14px;"
            "border-bottom:2px solid #dce3eb;}"
            "QLabel#imageSection{color:#087c81;font-weight:bold;padding:5px 0px;"
            "border-bottom:1px solid #e2eaf0;}"
            "QSlider::groove:horizontal{height:5px;background:#e2eaf0;border-radius:2px;}"
            "QSlider::sub-page:horizontal{background:#087c81;border-radius:2px;}"
            "QSlider::handle:horizontal{background:white;border:2px solid #087c81;"
            "width:13px;margin:-6px 0;border-radius:8px;}"
            "QSlider::handle:horizontal:hover{background:#d6efed;}"
            "QSlider::sub-page:horizontal:disabled{background:#bac9d4;}"
            "QSlider::handle:horizontal:disabled{border-color:#bac9d4;background:#f2f4f7;}"
            "QTabBar::tab:selected{color:#087c81;font-weight:bold;border-bottom:2px solid #087c81;}"
        );
        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(22,18,22,18);
        layout->setSpacing(12);
        for (auto title : {"设备与时间","拍照","主码流","辅码流","图像","高级图像"}) tabs->addTab(title);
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
        bar->addWidget(undo);
        bar->addStretch();
        bar->addWidget(leave);
        apply->setProperty("role","primary");
        bar->addWidget(apply);
        layout->addLayout(bar);
        for (auto btn : {reload,undo,leave,apply}) btn->setAutoDefault(false);
        connect(undo,&QPushButton::clicked,this,[this]{restoreEdits();});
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

