#ifndef PLAYCONTEXT_H
#define PLAYCONTEXT_H

class StreamBuffer;
class PlayerDialog;
class VideoPlayer;

struct PlayContext
{
    int fileid;
    int timestamp;
    StreamBuffer* streamBuffer;
    PlayerDialog* playerDialog;
    VideoPlayer* videoPlayer;

    PlayContext()
        : fileid(0), timestamp(0)
        , streamBuffer(nullptr)
        , playerDialog(nullptr)
        , videoPlayer(nullptr)
    {}
};

#endif // PLAYCONTEXT_H
