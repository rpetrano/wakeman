#ifndef _WAKEMAN_BACKGROUND_VIDEO_H
#define _WAKEMAN_BACKGROUND_VIDEO_H
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libswscale/swscale.h>
#include <libavutil/frame.h>
#include <cairo.h>

struct wakeman_video_player {
	AVFormatContext *fmt;
	AVCodecContext  *codec;
	SwsContext      *sws;
	AVFrame         *frame_yuv;
	AVFrame         *frame_rgb;

	int video_stream_index;

	// optional, can be garbage at first
	double fps;
	uint32_t frame_duration_ms;    // how long to show one frame
	uint32_t last_presentation_ms; // when we last advanced to a new frame
};

struct wakeman_video_player *wakeman_video_open(const char *path);
int wakeman_video_decode_next(struct wakeman_video_player *vp);
cairo_surface_t *wakeman_video_frame_surface(struct wakeman_video_player *vp);
void wakeman_video_close(struct wakeman_video_player *vp);

#endif
