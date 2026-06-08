QT       += core gui

greaterThan(QT_MAJOR_VERSION, 4): QT += widgets

CONFIG += c++11

# You can make your code fail to compile if it uses deprecated APIs.
# In order to do so, uncomment the following line.
#DEFINES += QT_DISABLE_DEPRECATED_BEFORE=0x060000    # disables all the APIs deprecated before Qt 6.0.0


include(./netapi/netapi.pri)
INCLUDEPATH += ./netapi

include(./md5/md5.pri)
INCLUDEPATH += ./md5

include(./sqlapi/sqlapi.pri)
INCLUDEPATH += ./sqlapi

SOURCES += \
    ckernel.cpp \
    logindialog.cpp \
    main.cpp \
    maindialog.cpp \
    mytablewidgetitem.cpp \
    packetqueue.cpp \
    playerdialog.cpp \
    streambuffer.cpp \
    videoplayer.cpp

HEADERS += \
    ckernel.h \
    common.h \
    logindialog.h \
    maindialog.h \
    mytablewidgetitem.h \
    packetqueue.h \
    playcontext.h \
    playerdialog.h \
    streambuffer.h \
    videoplayer.h

FORMS += \
    logindialog.ui \
    maindialog.ui \
    playerdialog.ui

INCLUDEPATH += $$PWD/../RadioPlayerDemo/ffmpeg-4.2.2/include \
               $$PWD/../RadioPlayerDemo/SDL2-2.0.10/include

LIBS += $$PWD/../RadioPlayerDemo/ffmpeg-4.2.2/lib/avcodec.lib \
        $$PWD/../RadioPlayerDemo/ffmpeg-4.2.2/lib/avdevice.lib \
        $$PWD/../RadioPlayerDemo/ffmpeg-4.2.2/lib/avfilter.lib \
        $$PWD/../RadioPlayerDemo/ffmpeg-4.2.2/lib/avformat.lib \
        $$PWD/../RadioPlayerDemo/ffmpeg-4.2.2/lib/avutil.lib \
        $$PWD/../RadioPlayerDemo/ffmpeg-4.2.2/lib/postproc.lib \
        $$PWD/../RadioPlayerDemo/ffmpeg-4.2.2/lib/swresample.lib \
        $$PWD/../RadioPlayerDemo/ffmpeg-4.2.2/lib/swscale.lib \
        $$PWD/../RadioPlayerDemo/SDL2-2.0.10/lib/x86/SDL2.lib

# Default rules for deployment.
qnx: target.path = /tmp/$${TARGET}/bin
else: unix:!android: target.path = /opt/$${TARGET}/bin
!isEmpty(target.path): INSTALLS += target

RESOURCES += \
    resource.qrc
