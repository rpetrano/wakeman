#include <gdk-pixbuf/gdk-pixbuf.h>
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libswscale/swscale.h>
#include <libavutil/imgutils.h>
#include <cairo.h>

#include "log.h"
#include "cairo.h"
#include "background-video.h"

cairo_surface_t *get_image(AVFrame *frame) {
	cairo_surface_t *image;

	GdkPixbuf *pixbuf = gdk_pixbuf_new_from_data(
		frame->data[0], GDK_COLORSPACE_RGB,
		0, 8, frame->width, frame->height,
		frame->linesize[0], NULL,
		NULL
	);
	if (!pixbuf) {
		wakeman_log(LOG_ERROR, "Failed to load background image.");
		return NULL;
	}
	image = gdk_cairo_image_surface_create_from_pixbuf(pixbuf);
	g_object_unref(pixbuf);

	return image;
}

int wakeman_video_decode_next(struct wakeman_video_player *vp) {
	AVPacket pkt;
	int got_frame = 0;

	if (!vp) {
		return -1;
	}

	while (!got_frame) {
		if (av_read_frame(vp->fmt, &pkt) < 0) {
			if (av_seek_frame(vp->fmt, -1, 0, AVSEEK_FLAG_BACKWARD) < 0) {
				wakeman_log(LOG_ERROR, "Failed to seek to the beginning of the clip.");
				return -1;
			}
			avcodec_flush_buffers(vp->codec);
			continue;
		}

		if (pkt.stream_index != vp->video_stream_index) {
			av_packet_unref(&pkt);
			continue;
		}

		if (avcodec_send_packet(vp->codec, &pkt) < 0) {
			av_packet_unref(&pkt);
			wakeman_log(LOG_ERROR, "Video decoding failed (avcodec_send_packet)");
			return -1;
		}
		av_packet_unref(&pkt);

		while (1) {
			int ret = avcodec_receive_frame(vp->codec, vp->frame_yuv);
			if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF)
				break;

			if (ret < 0) {
				wakeman_log(LOG_ERROR, "Video decoding failed (avcodec_receive_frame)");
				return -1;
			}

			// convert to RGB
			sws_scale(
					vp->sws,
					(const uint8_t * const *)vp->frame_yuv->data,
					vp->frame_yuv->linesize,
					0,
					vp->frame_yuv->height,
					vp->frame_rgb->data,
					vp->frame_rgb->linesize
					);

			got_frame = 1;
			break;
		}
	}

	return 0;
}

cairo_surface_t *wakeman_video_frame_surface(struct wakeman_video_player *vp) {
	if (!vp || !vp->frame_rgb) {
		return NULL;
	}
	return get_image(vp->frame_rgb);
}

struct wakeman_video_player *wakeman_video_open(const char *path) {
	struct wakeman_video_player *vp = calloc(1, sizeof(*vp));
	if (!vp) {
		wakeman_log(LOG_ERROR, "Failed to allocate video player.");
		return NULL;
	}

	if (avformat_open_input(&vp->fmt, path, NULL, NULL) < 0) {
		wakeman_log(LOG_ERROR, "Failed to read background video: %s", path);
		goto error;
	}

	if (avformat_find_stream_info(vp->fmt, NULL) < 0) {
		wakeman_log(LOG_ERROR, "Failed to load video streams for %s", path);
		goto error;
	}

	av_dump_format(vp->fmt, 0, path, 0);

	int video_stream = -1;
	for (unsigned int i = 0; i < vp->fmt->nb_streams; i++) {
		if (vp->fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) {
			video_stream = (int) i;
			break;
		}
	}
	if (video_stream == -1) {
		wakeman_log(LOG_ERROR, "Failed to find a video stream for %s", path);
		goto error;
	}
	vp->video_stream_index = video_stream;

	AVStream *st = vp->fmt->streams[video_stream];

	// try avg_frame_rate first, then fall back
	AVRational r = st->avg_frame_rate.num ? st->avg_frame_rate : st->r_frame_rate;
	double fps = av_q2d(r);
	if (fps <= 1e-3) {
		fps = 25.0; // sane default
	}

	vp->fps = fps;
	vp->frame_duration_ms = (uint32_t)(1000.0 / fps + 0.5);
	vp->last_presentation_ms = 0;

	AVCodecParameters *pCodecPar = st->codecpar;
	const AVCodec *pCodec = avcodec_find_decoder(pCodecPar->codec_id);
	if (pCodec == NULL) {
		wakeman_log(LOG_ERROR, "Unsupported video codec for %s", path);
		goto error;
	}

	vp->codec = avcodec_alloc_context3(pCodec);
	if (!vp->codec) {
		wakeman_log(LOG_ERROR, "Could not allocate codec context for %s", path);
		goto error;
	}
	if (avcodec_parameters_to_context(vp->codec, pCodecPar) < 0) {
		wakeman_log(LOG_ERROR, "Can't convert codec parameters for %s", path);
		goto error;
	}

	AVDictionary *optionsDict = NULL;
	if (avcodec_open2(vp->codec, pCodec, &optionsDict) < 0) {
		wakeman_log(LOG_ERROR, "Could not open video codec for %s", path);
		goto error;
	}

	vp->frame_yuv = av_frame_alloc();
	vp->frame_rgb = av_frame_alloc();

	if (vp->frame_yuv == NULL || vp->frame_rgb == NULL) {
		wakeman_log(LOG_ERROR, "Can't allocate AV frame.");
		goto error;
	}

	vp->sws = sws_getContext(
		vp->codec->width,
		vp->codec->height,
		vp->codec->pix_fmt,
		vp->codec->width,
		vp->codec->height,
		AV_PIX_FMT_RGB24,
		SWS_BILINEAR,
		NULL,
		NULL,
		NULL
	);
	if (!vp->sws) {
		wakeman_log(LOG_ERROR, "Can't create SWS context.");
		goto error;
	}

	if (av_image_alloc(
		vp->frame_rgb->data,
		vp->frame_rgb->linesize,
		vp->codec->width,
		vp->codec->height,
		AV_PIX_FMT_RGB24,
		1
	) < 0) {
		wakeman_log(LOG_ERROR, "Can't allocate image.");
		goto error;
	}

	vp->frame_rgb->width = vp->codec->width;
	vp->frame_rgb->height = vp->codec->height;
	return vp;

error:
	wakeman_video_close(vp);
	return NULL;
}

void wakeman_video_close(struct wakeman_video_player *vp) {
	if (!vp) {
		return;
	}

	if (vp->frame_rgb && vp->frame_rgb->data[0]) {
		av_freep(vp->frame_rgb->data);
	}
	if (vp->frame_rgb) {
		av_frame_free(&vp->frame_rgb);
	}
	if (vp->frame_yuv) {
		av_frame_free(&vp->frame_yuv);
	}
	if (vp->codec) {
		avcodec_free_context(&vp->codec);
	}
	if (vp->fmt) {
		avformat_close_input(&vp->fmt);
	}
	if (vp->sws) {
		sws_freeContext(vp->sws);
	}
	free(vp);
}
