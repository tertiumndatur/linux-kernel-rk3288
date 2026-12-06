#ifndef __SOUND_PCM_SYNC_STREAM
#define __SOUND_PCM_SYNC_STREAM

struct snd_pcm_sync_stream_syncdata {
	ktime_t tstamp_delta;			// How many samples were transfered
	snd_pcm_uframes_t frames_delta;	// How long did it take
	unsigned int nominal_srate;		// Nominal sample rate
};

struct snd_pcm_sync_stream_callbacks {
	void (*on_sync_stream_started)(void * handle);
	void (*on_sync_stream_period_elapsed)(void * handle, struct snd_pcm_sync_stream_syncdata *syncdata);
	void (*on_sync_stream_stopped)(void * handle);
};


int snd_pcm_register_sync_stream_callbacks(void *target_handle, struct snd_pcm_sync_stream_callbacks *callbacks);
int snd_pcm_unregister_sync_stream_callbacks(void *target_handle);

int snd_pcm_on_sync_stream_started(void);
int snd_pcm_on_sync_stream_stopped(void);
int snd_pcm_on_sync_stream_period_elapsed(struct snd_pcm_sync_stream_syncdata *syncdata);

#endif
