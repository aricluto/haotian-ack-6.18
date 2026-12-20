#ifndef _FAKE_SG_H
#define _FAKE_SG_H
#include <stdlib.h>
#include <string.h>
#include <linux/types.h>
#include <linux/mm.h>

struct scatterlist {
	struct page *page;
	unsigned int offset;
	unsigned int length;
};
struct sg_table {
	struct scatterlist *sgl;
	unsigned int nents;
	unsigned int orig_nents;
};

int hosttest_sg_alloc_fail(void) __attribute__((weak));
void hosttest_sg_free_hook(struct sg_table *sgt) __attribute__((weak));

static inline struct page *sg_page(struct scatterlist *sg) { return sg->page; }
static inline phys_addr_t sg_phys(struct scatterlist *sg)
{
	return page_to_phys(sg_page(sg)) + sg->offset;
}
static inline struct scatterlist *sg_next(struct scatterlist *sg)
{
	return sg + 1;
}
static inline int sg_alloc_table_from_pages_segment(struct sg_table *sgt,
		struct page **pages, unsigned int n_pages, unsigned int offset,
		unsigned long size, unsigned int max_segment, int gfp_mask)
{
	struct scatterlist *sgl;
	unsigned long max_pages;
	unsigned int nents = 0;
	unsigned int i = 0;

	(void)gfp_mask;
	if (!sgt || !pages || !n_pages || !size)
		return -EINVAL;
	if (hosttest_sg_alloc_fail && hosttest_sg_alloc_fail())
		return -ENOMEM;
	if (offset >= PAGE_SIZE)
		return -EINVAL;
	if (size > (unsigned long)n_pages * PAGE_SIZE - offset)
		return -EINVAL;
	sgl = calloc(n_pages, sizeof(*sgl));
	if (!sgl)
		return -ENOMEM;
	max_pages = max_segment == 0xffffffffU ? n_pages : max_segment >> PAGE_SHIFT;
	if (!max_pages)
		max_pages = 1;
	while (i < n_pages && size) {
		unsigned int start = i;
		unsigned int off = start == 0 ? offset : 0;
		unsigned long chunk;

		while (i + 1 < n_pages) {
			unsigned long next_pages = (unsigned long)(i + 2 - start);

			if (pages[i + 1]->paddr != pages[i]->paddr + PAGE_SIZE)
				break;
			if (next_pages > max_pages)
				break;
			i++;
		}
		i++;
		chunk = (unsigned long)(i - start) * PAGE_SIZE - off;
		if (chunk > size)
			chunk = size;
		sgl[nents].page = pages[start];
		sgl[nents].offset = off;
		sgl[nents].length = (unsigned int)chunk;
		nents++;
		size -= chunk;
	}
	sgt->sgl = sgl;
	sgt->nents = nents;
	sgt->orig_nents = nents;
	return 0;
}
static inline void sg_free_table(struct sg_table *s)
{
	if (!s)
		return;
	if (hosttest_sg_free_hook)
		hosttest_sg_free_hook(s);
	free(s->sgl);
	s->sgl = NULL;
	s->nents = 0;
	s->orig_nents = 0;
}
#endif
