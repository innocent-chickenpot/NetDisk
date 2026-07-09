#include "playerdialog.h"
#include <iostream>
#include <QApplication>

using namespace std;
#undef main
int main(int argc, char *argv[])
{
    QApplication a(argc, argv);
    PlayerDialog w;

    cout << "Hello FFmpeg!" << endl;
    av_register_all();
    unsigned version = avcodec_version();
    cout << "version is:" << version<<endl;
    w.show();
    return a.exec();
}
