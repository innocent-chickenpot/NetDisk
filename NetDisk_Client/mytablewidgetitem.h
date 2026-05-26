#ifndef MYTABLEWIDGETITEM_H
#define MYTABLEWIDGETITEM_H

#include <QTableWidgetItem>
#include "common.h"
class MainDialog;
class MyTableWidgetItem : public QTableWidgetItem
{
public slots:
    void slot_setInfo(FileInfo & info);
private:
    FileInfo m_info;
    friend class MainDialog;
public:
    MyTableWidgetItem();
};

#endif // MYTABLEWIDGETITEM_H
