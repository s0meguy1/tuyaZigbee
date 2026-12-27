/* The part of the pretend lamp that needs the PC's own C library. The SDK has its
 * own idea of size_t, so its headers and these cannot be in one file. */
#include <stdio.h>
#include <stdlib.h>

void host_note(const char *text, unsigned int a, unsigned int b)
{
	fprintf(stderr, text, a, b);
}

/* Room for one more entry in a growing list. */
void *host_grow(void *list, int used, int *cap, unsigned long entry)
{
	if(used < *cap){
		return list;
	}
	*cap = *cap ? *cap * 2 : 256;
	list = realloc(list, *cap * entry);
	if(!list){
		abort();
	}
	return list;
}

void *host_alloc(unsigned int size){ return malloc(size ? size : 1); }
void host_free(void *p){ free(p); }
void host_abort(void){ abort(); }
