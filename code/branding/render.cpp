// 按原厂 BMP 模板打包，沿用厂商位图头部、行方向和尾部对齐。
// 只对用户提供的 PNG 做等比例缩放并将透明度叠加到黑色底上。
#include <QFile>
#include <QImage>
#include <QPainter>
#include <QSaveFile>
#include <QtEndian>
#include <cstdio>

int main(int argc,char **argv)
{
    if (argc != 4) return 2;
    QFile orig(argv[1]), png(argv[2]);
    if (!orig.open(QIODevice::ReadOnly) || !png.open(QIODevice::ReadOnly)) return 1;
    auto bmp=orig.readAll(), data=png.readAll();
    if (!bmp.startsWith("BM") || bmp.size()!=751556 ||
        qFromLittleEndian<quint32>(bmp.constData()+10)!=54 ||
        qFromLittleEndian<qint32>(bmp.constData()+18)!=500 ||
        qFromLittleEndian<qint32>(bmp.constData()+22)!=-501 ||
        qFromLittleEndian<quint16>(bmp.constData()+28)!=24 ||
        qFromLittleEndian<quint32>(bmp.constData()+30)!=0) return 3;
    QImage src=QImage::fromData(data,"PNG");
    if (src.size()!=QSize(2706,300)) return 4;
    QImage logo=src.convertToFormat(QImage::Format_ARGB32_Premultiplied)
                   .scaledToWidth(484,Qt::SmoothTransformation);
    QImage canvas(500,501,QImage::Format_RGB32);
    canvas.fill(Qt::black);
    QPainter p(&canvas);
    p.drawImage((500-logo.width())/2,(501-logo.height())/2,logo);
    p.end();
    auto pixels=canvas.convertToFormat(QImage::Format_BGR888);
    for(int row=0;row<501;++row)
        memcpy(bmp.data()+54+1500*row,pixels.constScanLine(row),1500);
    QSaveFile out(argv[3]);
    if (!out.open(QIODevice::WriteOnly) || out.write(bmp)!=bmp.size() || !out.commit()) return 5;
    QImage check(argv[3]);
    if (check.convertToFormat(QImage::Format_RGB32)!=canvas) return 6;
    printf("BMP roundtrip OK (%d x %d)\n",logo.width(),logo.height());
    return 0;
}
