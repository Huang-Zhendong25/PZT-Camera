#include "studio.h"

void skin(QApplication &app)
{
    app.setApplicationName("LUSTER 相机控制台");
    app.setStyle("Fusion");
    app.setFont(QFont("WenQuanYi Micro Hei",11));
    QPalette pal=app.style()->standardPalette();
    pal.setColor(QPalette::Highlight,QColor("#087c81"));
    app.setPalette(pal);
    QFile style(":/studio.qss");
    if(style.open(QIODevice::ReadOnly)) app.setStyleSheet(QString::fromUtf8(style.readAll()));
}

// Scale-independent control icons, also used in the empty preview.
static void shape(QPainter &p,const QString &s,QColor c){
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(c,1.8,Qt::SolidLine,Qt::RoundCap,Qt::RoundJoin));
    auto line=[&](int a,int b,int x,int y){ p.drawLine(a,b,x,y); };
    if(s=="play" || s=="record" || s=="stop"){
        p.setBrush(c);p.setPen(Qt::NoPen);
        if(s=="play")p.drawPolygon(QPolygonF({{6,3},{21,12},{6,21}}));
        if(s=="record")p.drawEllipse(QPoint(12,12),8,8);
        if(s=="stop")p.drawRoundedRect(QRectF(5,5,14,14),2.7,2.7);
    }else if(s=="help"){
        p.drawEllipse(QPoint(12,12),9,9);
        QPainterPath mark;mark.moveTo(9,9);mark.cubicTo(9,5.5,15.5,5.5,15.5,9);
        mark.cubicTo(15.5,11.2,12,11,12,13.5);p.drawPath(mark);p.drawPoint(12,17);
    }else if(s=="photo"){
        p.drawPolygon(QPolygon({{2,7},{7,7},{9,4},{15,4},{17,7},{22,7},{22,20},{2,20}}));
        p.drawEllipse(QPoint(12,13),4,4);
    }else if(s=="folder"){
        p.drawPolygon(QPolygon({{2,5},{9,5},{12,8},{22,8},{22,20},{2,20}}));
        line(2,10,22,10);
    }else if(s=="settings"){
        for(int i=0;i<3;i++){int y=5+i*7,x=i==1?15:9;line(3,y,x-3,y);line(x+3,y,21,y);
            p.drawEllipse(QPointF(x,y),2.6,2.6);}
    }else if(s=="refresh"){
        p.drawArc(4,4,16,16,30*16,290*16);line(20,3,20,9);line(14,9,20,9);
    }else if(s=="focus" || s=="screen"){
        p.translate(12,12);
        for(int i=0;i<4;i++){line(-9,-4,-9,-9);line(-9,-9,-4,-9);p.rotate(90);}
        if(s=="focus")p.drawEllipse(QPoint(0,0),4,4);
    }else if(s=="lens"){
        p.translate(12,12);
        p.drawEllipse(QPoint(0,0),10,10);
        for(int i=0;i<6;++i){line(-9,-4,2,-4);p.rotate(60);}
    }else if(s=="plus" || s=="minus"){
        p.drawEllipse(QPoint(10,10),7,7);line(7,10,13,10);
        if(s=="plus")line(10,7,10,13);
        line(15,15,21,21);
    }else if(s=="log"){
        for(int y:{5,12,19}){line(3,y,4,y);line(9,y,21,y);}
    }else if(s=="disk"){
        p.drawRoundedRect(2,5,20,14,3,3); line(3,12,21,12);line(16,15,18,15);
    }else if(s=="temp"){
        p.drawRoundedRect(9,2,6,14,3,3);p.setBrush(c);p.drawEllipse(QPoint(12,17),4,4);line(12,9,12,15);
    }else if(s=="pad"){
        p.translate(12,12);p.drawEllipse(QPoint(0,0),6,6);
        for(int i=0;i<4;i++){line(0,-10,0,-6);p.rotate(90);}
    }else if(s=="video"){
        p.drawRoundedRect(2,6,13,12,2,2); p.drawPolygon(QPolygon({{15,11},{22,7},{22,17},{15,13}}));
    }else if(s=="U" || s=="D" || s=="R" || s=="L"){
        p.translate(12,12);
        p.rotate(s=="U"?0:s=="D"?180:s=="R"?90:270);
        line(-6,2,0,-4);line(0,-4,6,2);
    }
}

QIcon glyph(QString name,QColor color)
{
    QPixmap px(72,72);px.fill(Qt::transparent);
    QPainter p(&px);p.scale(3,3);shape(p,name,color);p.end();
    return QIcon(px);
}

QPushButton *button(const QString &id,const QString &text,const QString &icon,const QString &role)
{
    auto *b=new QPushButton(text);
    b->setObjectName(id);
    b->setProperty("role",role);
    b->setCursor(Qt::PointingHandCursor);
    b->setIconSize({18,18});
    if(!icon.isEmpty()) b->setIcon(glyph(icon,(role=="primary"||role=="record")?"#ffffff":
            role=="stop"?"#ce2f42":role=="secondary"?"#087c81":"#3e536a"));
    return b;
}

QLabel *textLabel(const QString &text,const QString &role)
{
    auto *l=new QLabel(text);
    l->setTextFormat(Qt::PlainText);l->setProperty("role",role);
    return l;
}

Viewer::Viewer()
{
    setMinimumSize(300,205);
    setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Expanding);
    setAttribute(Qt::WA_OpaquePaintEvent);
}

QRect Viewer::imageRect() const
{
    QRect r(QPoint(),frame.size().scaled(size(),Qt::KeepAspectRatio));
    r.moveCenter(rect().center());return r;
}

void Viewer::mousePressEvent(QMouseEvent *e)
{
    if(e->button()==Qt::LeftButton && live && pick && !frame.isNull()){
        const auto r=imageRect();
        const auto p=e->position();
        if(r.contains(p.toPoint()) && r.width()>0 && r.height()>0)
            pick({(p.x()-r.x())/r.width(),(p.y()-r.y())/r.height()});
    }
}

void Viewer::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    int w=width(),h=height(),cx=w/2,cy=h/2;
    p.fillRect(rect(),QColor("#f1f4f8"));
    QPainterPath mask;mask.addRoundedRect(rect(),12,12);
    p.setClipPath(mask);
    if(frame.isNull()){
        QRadialGradient grad(cx,cy,qMax(w,h)*0.68);
        grad.setColorAt(0,QColor("#1a3044"));grad.setColorAt(1,QColor("#0c1523"));
        p.fillRect(rect(),grad);
        p.setPen(QColor(170,215,255,18));
        for(int x=cx%34;x<w;x+=34)
            for(int y=cy%34;y<h;y+=34)p.drawPoint(x,y);
        p.save();p.translate(cx,cy);
        p.setPen(QPen(QColor("#3f566a"),1.6));
        for(int i:{-1,1}) for(int j:{-1,1}){
            int x=i*(cx-26),y=j*(cy-72);
            p.drawLine(x,y,x-16*i,y);p.drawLine(x,y,x,y-16*j);
        }
        p.restore();
        if(h>290){
            p.setBrush(QColor(65,105,130,38));p.setPen(QColor("#365267"));
            p.drawEllipse(QPoint(cx,cy-36),40,40);
            p.save();p.translate(cx-20,cy-56);p.scale(1.67,1.67);shape(p,"video",QColor("#99c6cf"));p.restore();
        }
        int base=h>290?cy+21:cy-25;
        QFont f=font();f.setPixelSize(19);f.setBold(true);p.setFont(f);p.setPen(QColor("#edf4fa"));
        p.drawText(QRect(20,base,w-40,30),Qt::AlignCenter,state);
        f.setBold(false);f.setPixelSize(14);p.setFont(f);p.setPen(QColor("#9cb0c4"));
        p.drawText(QRect(20,base+35,w-40,26),Qt::AlignCenter,hint);
    }else{
        p.fillRect(rect(),Qt::black);
        const QRect r=imageRect();
        p.setRenderHint(QPainter::SmoothPixmapTransform);
        p.drawImage(r,frame);
        if(!focusArea.isEmpty()){
            p.save();p.setClipRect(r);
            p.translate(r.topLeft());p.scale(double(r.width())/frame.width(),double(r.height())/frame.height());
            p.setBrush(Qt::NoBrush);p.setPen(QPen(QColor(0,0,0,110),3));
            p.drawRoundedRect(focusArea,5,5);p.setPen(QPen(QColor("#53ebc4"),1.8));
            p.drawRoundedRect(focusArea,5,5);p.restore();
        }
    }
    QFont f=font();f.setPixelSize(13);f.setBold(false);p.setFont(f);
    auto badge=[&](QString text,int x,int y,QColor dot){
        int span=p.fontMetrics().horizontalAdvance(text)+40;
        if(x<0)x=w-span-16;
        p.setPen(Qt::NoPen);p.setBrush(QColor(6,16,28,180));p.drawRoundedRect(x,y,span,30,7,7);
        p.setBrush(dot);p.drawEllipse(QPoint(x+15,y+15),4,4);
        p.setPen(QColor("#edf4fa"));p.drawText(QRect(x+28,y,span-32,30),Qt::AlignVCenter,text);
    };
    badge(live?"实时预览":"画面待机",16,16,live?"#46dfb6":"#8197aa");
    if(writing)badge("REC  "+duration,-1,16,"#ff4057");
    if(live&&!detail.isNull()&&h>=270&&w>=420){
        // A native crop makes subtle high-frequency changes visible even
        // when the live substream is heavily downsampled.
        const int side=qMin(200,qMin(h/3,w/4));
        const int left=focusArea.center().x()>frame.width()*0.58?14:w-side-26;
        QRect outer(left,h-side-92,side+12,side+40);
        p.setPen(QPen(QColor("#76d8cc"),1));p.setBrush(QColor(8,24,38,230));
        p.drawRoundedRect(outer,8,8);
        const int crop=qMin(side,qMin(detail.width(),detail.height()));
        p.drawImage(QRect(left+6,outer.y()+6,side,side),detail,
                    QRect((detail.width()-crop)/2,(detail.height()-crop)/2,crop,crop));
        p.setPen(Qt::white);
        p.drawText(QRect(left+3,outer.y()+side+7,side+6,29),Qt::AlignCenter,
                   p.fontMetrics().elidedText(detailText,Qt::ElideRight,side+3));
    }
    if(live)badge(QString("%1 × %2   %3").arg(frame.width()).arg(frame.height()).arg(decoder),16,h-46,"#7cc7ff");
}
