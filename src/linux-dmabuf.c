/*
 * Copyright © 2014 Collabora, Ltd.
 *
 * Permission to use, copy, modify, distribute, and sell this software and
 * its documentation for any purpose is hereby granted without fee, provided
 * that the above copyright notice appear in all copies and that both that
 * copyright notice and this permission notice appear in supporting
 * documentation, and that the name of the copyright holders not be used in
 * advertising or publicity pertaining to distribution of the software
 * without specific, written prior permission.  The copyright holders make
 * no representations about the suitability of this software for any
 * purpose.  It is provided "as is" without express or implied warranty.
 *
 * THE COPYRIGHT HOLDERS DISCLAIM ALL WARRANTIES WITH REGARD TO THIS
 * SOFTWARE, INCLUDING ALL IMPLIED WARRANTIES OF MERCHANTABILITY AND
 * FITNESS, IN NO EVENT SHALL THE COPYRIGHT HOLDERS BE LIABLE FOR ANY
 * SPECIAL, INDIRECT OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES WHATSOEVER
 * RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN ACTION OF
 * CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF OR IN
 * CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

#include "config.h"

#include <unistd.h>
#include <stdlib.h>
#include <sys/param.h>

#include "compositor.h"
#include "linux-dmabuf.h"
#include "linux-dmabuf-server-protocol.h"

/* A dmabuf_item represents one logical buffer (i.e. will become one
 * wl_buffer), and is part of a batch-creation request. */
struct dmabuf_item {
	struct wl_resource *resource;
	int width;
	int height;
	uint32_t format;
	bool gl_coords;
	int n_planes;
	int fds[MAX_DMABUF_PLANES];
	int32_t offsets[MAX_DMABUF_PLANES];
	uint32_t strides[MAX_DMABUF_PLANES];
};

/* A batch represents a collection of logical buffers grouped into one
 * creation request. */
struct dmabuf_batch {
	struct wl_resource *resource;
	struct wl_array bufs; /* struct dmabuf_item */
};

static void
dmabuf_item_add_plane(struct wl_client *client, struct wl_resource *resource,
		      int32_t plane, int32_t fd, int32_t offset,
		      uint32_t stride)
{
	struct dmabuf_item *buf = wl_resource_get_user_data(resource);

	if (plane >= MAX_DMABUF_PLANES) {
		wl_resource_post_error(resource,
			ZLINUX_DMABUF_ERROR_FORMAT_DMABUFS_MISMATCH,
			"invalid plane id %d", plane);
		return;
	}

	if (buf->fds[plane] >= 0) {
		wl_resource_post_error(resource,
			ZLINUX_DMABUF_ERROR_FORMAT_DMABUFS_MISMATCH,
			"duplicate fd for plane %d", plane);
		return;
	}

	buf->fds[plane] = fd;
	buf->offsets[plane] = offset;
	buf->strides[plane] = stride;
	buf->n_planes = MAX(buf->n_planes, plane + 1);
}

static const struct zlinux_dmabuf_buffer_create_interface
                    dmabuf_item_implementation = {
	dmabuf_item_add_plane
};

static void
destroy_dmabuf_batch(struct wl_resource *dmabuf_batch_resource)
{
	struct dmabuf_batch *batch;
	struct dmabuf_item *buf;
	int plane;

	batch = wl_resource_get_user_data(dmabuf_batch_resource);

	wl_array_for_each(buf, &batch->bufs) {
		for (plane = 0; plane < buf->n_planes; plane++)
			close(buf->fds[plane]);
		if (buf->resource)
			wl_resource_destroy(buf->resource);
	}
	wl_array_release(&batch->bufs);

	free(batch);
}

static void
dmabuf_batch_destroy(struct wl_client *client, struct wl_resource *resource)
{
	wl_resource_destroy(resource);
}

static void
dmabuf_batch_add_buffer(struct wl_client *client, struct wl_resource *resource,
                        uint32_t item_id, int32_t width, int32_t height,
                        uint32_t format, uint32_t gl_coords)
{
	struct dmabuf_batch *batch = wl_resource_get_user_data(resource);
	struct dmabuf_item *buf;
	int plane;

	buf = wl_array_add(&batch->bufs, sizeof *buf);
	if (!buf) {
		wl_client_post_no_memory(client);
		return;
	}

	buf->n_planes = 0;
	buf->width = width;
	buf->height = height;
	buf->format = format;
	buf->gl_coords = gl_coords;
	for (plane = 0; plane < MAX_DMABUF_PLANES; plane++) {
		buf->fds[plane] = -1;
		buf->offsets[plane] = 0;
		buf->strides[plane] = 0;
	}

	buf->resource = wl_resource_create(client,
	                                   &zlinux_dmabuf_buffer_create_interface,
	                                   1, item_id);
	if (!buf->resource) {
		wl_client_post_no_memory(client);
		return;
	}
	wl_resource_set_implementation(buf->resource,
	                               &dmabuf_item_implementation,
	                               buf,
	                               NULL);
}

static void
linux_dmabuf_buffer_close(struct linux_dmabuf_buffer *buffer)
{
	int i;

	for (i = MAX_DMABUF_PLANES - 1; i >= 0; i--) {
		if (buffer->dmabuf_fd[i] >= 0)
			close(buffer->dmabuf_fd[i]);
		buffer->dmabuf_fd[i] = -1;
	}
}

static void
destroy_linux_dmabuf_buffer(struct wl_resource *resource)
{
	struct linux_dmabuf_buffer *buffer;

	buffer = wl_resource_get_user_data(resource);
	linux_dmabuf_buffer_close(buffer);
	free(buffer);
}

static void
linux_dmabuf_buffer_destroy(struct wl_client *client,
			    struct wl_resource *resource)
{
	wl_resource_destroy(resource);
}

static const struct wl_buffer_interface linux_dmabuf_buffer_implementation = {
	linux_dmabuf_buffer_destroy
};

static int
is_linux_dmabuf_supported(struct linux_dmabuf_buffer *buffer)
{
	/* XXX: todo */
	/* XXX: verify from the renderer, that this is ok */
	return 1;
}

static void
item_do_create(struct wl_client *client, struct dmabuf_item *item)
{
	struct linux_dmabuf_buffer *buffer = NULL;
	int plane;

	for (plane = 0; plane < item->n_planes; plane++) {
		if (item->fds[plane] == -1 || item->offsets[plane] < 0 ||
		    item->strides[plane] == 0) {
    			wl_resource_post_error(item->resource,
				ZLINUX_DMABUF_ERROR_FORMAT_DMABUFS_MISMATCH,
				"invalid fd (%d), stride (%d) or offset (%u) "
				"for plane %d",
				item->fds[plane],
				item->strides[plane],
				item->offsets[plane],
				plane);
			goto failed;
		}
	}

	buffer = zalloc(sizeof *buffer);
	if (!buffer) {
		wl_resource_post_no_memory(item->resource);
		return;
	}

	buffer->width = item->width;
	buffer->height = item->height;
	buffer->format = item->format;
	buffer->gl_coords = item->gl_coords;
	buffer->n_planes = item->n_planes;

	for (plane = 0; plane < item->n_planes; plane++) {
		buffer->dmabuf_fd[plane] = item->fds[plane];
		item->fds[plane] = -1;
		buffer->offset[plane] = item->offsets[plane];
		buffer->stride[plane] = item->strides[plane];
	}

	for (; plane < MAX_DMABUF_PLANES; plane++)
		buffer->dmabuf_fd[plane] = -1;

	if (!is_linux_dmabuf_supported(buffer))
		goto failed;

	buffer->resource = wl_resource_create(client, &wl_buffer_interface,
					      1, 0);
	if (!buffer->resource) {
		wl_resource_post_no_memory(item->resource);
		goto failed;
	}

	wl_resource_set_implementation(buffer->resource,
				       &linux_dmabuf_buffer_implementation,
				       buffer, destroy_linux_dmabuf_buffer);

	zlinux_dmabuf_buffer_create_send_succeeded(item->resource,
	                                           buffer->resource);
	wl_resource_destroy(item->resource);
	item->resource = NULL;
	return;

failed:
	zlinux_dmabuf_buffer_create_send_failed(item->resource);
	wl_resource_destroy(item->resource);
	item->resource = NULL;

	if (buffer)
		linux_dmabuf_buffer_close(buffer);
	free(buffer);

	for (plane = 0; plane < MAX_DMABUF_PLANES; plane++) {
		if (item->fds[plane] >= 0)
			close(item->fds[plane]);
	}
}

static void
dmabuf_batch_create(struct wl_client *client, struct wl_resource *resource)
{
	struct dmabuf_batch *batch = wl_resource_get_user_data(resource);
	struct dmabuf_item *item;

	wl_array_for_each(item, &batch->bufs)
		item_do_create(client, item);
}

static const struct zlinux_dmabuf_batch_interface
                    dmabuf_batch_implementation = {
	dmabuf_batch_destroy,
	dmabuf_batch_add_buffer,
	dmabuf_batch_create
};

static void
linux_dmabuf_destroy(struct wl_client *client, struct wl_resource *resource)
{
	wl_resource_destroy(resource);
}

static void
linux_dmabuf_create_batch(struct wl_client *client,
			  struct wl_resource *parent_resource,
			  uint32_t batch_id)
{
	struct dmabuf_batch *batch;
	uint32_t version = wl_resource_get_version(parent_resource);

	batch = zalloc(sizeof *batch);
	if (!batch)
		goto err_out;

	batch->resource = wl_resource_create(client,
	                                     &zlinux_dmabuf_batch_interface,
					     version,
					     batch_id);
	if (!batch->resource)
		goto err_dealloc;

	wl_resource_set_implementation(batch->resource,
				       &dmabuf_batch_implementation,
				       batch, destroy_dmabuf_batch);

	wl_array_init(&batch->bufs);

	return;

err_dealloc:
	free(batch);

err_out:
	wl_resource_post_no_memory(parent_resource);
}

WL_EXPORT struct linux_dmabuf_buffer *
linux_dmabuf_buffer_get(struct wl_resource *resource)
{
	if (!resource)
		return NULL;

	if (wl_resource_instance_of(resource, &wl_buffer_interface,
				    &linux_dmabuf_buffer_implementation))
		return wl_resource_get_user_data(resource);
	return NULL;
}

static const struct zlinux_dmabuf_interface linux_dmabuf_implementation = {
	linux_dmabuf_destroy,
	linux_dmabuf_create_batch,
};

static void
bind_linux_dmabuf(struct wl_client *client,
		  void *data, uint32_t version, uint32_t id)
{
	struct weston_compositor *compositor = data;
	struct wl_resource *resource;

	resource = wl_resource_create(client, &zlinux_dmabuf_interface,
				      MIN(version, 1), id);
	if (resource == NULL) {
		wl_client_post_no_memory(client);
		return;
	}

	wl_resource_set_implementation(resource, &linux_dmabuf_implementation,
				       compositor, NULL);

	/* EGL_EXT_image_dma_buf_import does not provide a way to query the
	 * supported pixel formats. */
	/* XXX: send formats */
}

WL_EXPORT int
linux_dmabuf_setup(struct weston_compositor *compositor)
{
	if (!wl_global_create(compositor->wl_display,
			      &zlinux_dmabuf_interface, 1,
			      compositor, bind_linux_dmabuf))
		return -1;

	return 0;
}
