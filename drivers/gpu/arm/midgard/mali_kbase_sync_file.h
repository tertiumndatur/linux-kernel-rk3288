/* SPDX-License-Identifier: GPL-2.0 */
#ifndef MALI_KBASE_SYNC_FILE_H
#define MALI_KBASE_SYNC_FILE_H

struct kbase_jd_atom;

int kbase_stream_create(const char *name, int *out_fd);
int kbase_fence_validate(int fd);
int kbase_sync_file_prepare(struct kbase_jd_atom *katom);
int kbase_sync_file_process(struct kbase_jd_atom *katom);
void kbase_sync_file_cancel_wait(struct kbase_jd_atom *katom);
void kbase_sync_file_finish(struct kbase_jd_atom *katom);

#endif
