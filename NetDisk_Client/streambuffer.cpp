#include "streambuffer.h"
#include <cstdio>
#include <cstring>
#include <algorithm>

StreamBuffer::StreamBuffer(int totalSize)
    : m_bufSize(kBufferSize)
    , m_readPos(0)
    , m_writePos(0)
    , m_dataSize(0)
    , m_eof(false)
    , m_totalSize(totalSize)
    , m_totalRead(0)
{
    m_buffer = new uint8_t[m_bufSize];
}

StreamBuffer::~StreamBuffer()
{
    delete[] m_buffer;
}

int StreamBuffer::write(const uint8_t* data, int len)
{
    if (len <= 0) return 0;
    QMutexLocker locker(&m_mutex);
    if (m_eof) return -1;

    int totalWritten = 0;
    while (totalWritten < len)
    {
        while (m_dataSize >= m_bufSize && !m_eof)
            m_condWritable.wait(&m_mutex);

        int space = m_bufSize - m_dataSize;
        if (space <= 0) continue;

        int toWrite = std::min(len - totalWritten, space);
        int writeEnd = m_bufSize - m_writePos;
        int firstPart = std::min(toWrite, writeEnd);

        memcpy(m_buffer + m_writePos, data + totalWritten, firstPart);
        if (toWrite > firstPart)
            memcpy(m_buffer, data + totalWritten + firstPart, toWrite - firstPart);

        m_writePos = (m_writePos + toWrite) % m_bufSize;
        m_dataSize += toWrite;
        totalWritten += toWrite;

        m_condReadable.wakeAll();
    }
    return totalWritten;
}

int StreamBuffer::read(uint8_t* buf, int size)
{
    QMutexLocker locker(&m_mutex);

    while (m_dataSize == 0 && !m_eof)
        m_condReadable.wait(&m_mutex);

    if (m_dataSize == 0 && m_eof)
        return 0;

    int toRead = std::min(size, m_dataSize);
    int readEnd = m_bufSize - m_readPos;
    int firstPart = std::min(toRead, readEnd);

    memcpy(buf, m_buffer + m_readPos, firstPart);
    if (toRead > firstPart)
        memcpy(buf + firstPart, m_buffer, toRead - firstPart);

    m_readPos = (m_readPos + toRead) % m_bufSize;
    m_dataSize -= toRead;
    m_totalRead += toRead;

    m_condWritable.wakeAll();
    return toRead;
}

int64_t StreamBuffer::seek(int64_t offset, int whence)
{
    QMutexLocker locker(&m_mutex);

    int64_t targetPos;
    switch (whence)
    {
    case SEEK_SET:
        targetPos = offset;
        break;
    case SEEK_CUR:
        targetPos = m_totalRead + offset;
        break;
    case SEEK_END:
        targetPos = m_totalSize + offset;
        break;
    default:
        return -1;
    }

    if (targetPos < 0 || targetPos > m_totalSize)
        return -1;

    int bufStart = m_totalRead - m_dataSize;
    if (targetPos >= bufStart && targetPos <= m_totalRead)
    {
        int delta = (int)(targetPos - m_totalRead);
        m_readPos = (m_readPos + delta) % m_bufSize;
        if (m_readPos < 0) m_readPos += m_bufSize;
        m_dataSize -= delta;
        m_totalRead = (int)targetPos;
        m_eof = false;
        m_condWritable.wakeAll();
        return targetPos;
    }

    m_readPos = 0;
    m_writePos = 0;
    m_dataSize = 0;
    m_totalRead = (int)targetPos;
    m_eof = false;
    m_condWritable.wakeAll();
    return targetPos;
}

void StreamBuffer::setEOF()
{
    QMutexLocker locker(&m_mutex);
    m_eof = true;
    m_condReadable.wakeAll();
}

bool StreamBuffer::isEOF() const
{
    return m_eof;
}

int StreamBuffer::totalSize() const
{
    return m_totalSize;
}

int StreamBuffer::totalRead() const
{
    return m_totalRead;
}

int StreamBuffer::needMoreData() const
{
    QMutexLocker locker((QMutex*)&m_mutex);
    return m_dataSize < kLowWater ? 1 : 0;
}
