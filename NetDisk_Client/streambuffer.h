#ifndef STREAMBUFFER_H
#define STREAMBUFFER_H

#include <QMutex>
#include <QWaitCondition>
#include <cstdint>

class StreamBuffer
{
public:
    StreamBuffer(int totalSize);
    ~StreamBuffer();

    int write(const uint8_t* data, int len);
    int read(uint8_t* buf, int size);
    int64_t seek(int64_t offset, int whence);

    void setEOF();
    bool isEOF() const;
    int totalSize() const;
    int totalRead() const;
    int needMoreData() const;

private:
    uint8_t* m_buffer;
    int m_bufSize;
    int m_readPos;
    int m_writePos;
    int m_dataSize;

    QMutex m_mutex;
    QWaitCondition m_condReadable;
    QWaitCondition m_condWritable;

    bool m_eof;
    int m_totalSize;
    int m_totalRead;

    static const int kLowWater  = 2 * 1024 * 1024;
    static const int kHighWater = 6 * 1024 * 1024;
    static const int kBufferSize = 8 * 1024 * 1024;
};

#endif // STREAMBUFFER_H
