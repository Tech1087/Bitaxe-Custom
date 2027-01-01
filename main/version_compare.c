#include "version_compare.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

int version_compare(const char *a, const char *b)
{
    if (*a == 'v' || *a == 'V') a++;
    if (*b == 'v' || *b == 'V') b++;
    for (int i = 0; i < 3; i++) {
        char *ea, *eb;
        unsigned long na = isdigit((unsigned char)*a) ? strtoul(a, &ea, 10) : (ea = (char *)a, 0);
        unsigned long nb = isdigit((unsigned char)*b) ? strtoul(b, &eb, 10) : (eb = (char *)b, 0);
        if (na != nb) return na < nb ? -1 : 1;
        a = *ea == '.' ? ea + 1 : ea;
        b = *eb == '.' ? eb + 1 : eb;
    }
    /* What is left is a test version like -rc2, or nothing. */
    if (!*a || !*b) return !*a && !*b ? 0 : !*a ? 1 : -1;
    while (*a && *b) {
        if (isdigit((unsigned char)*a) && isdigit((unsigned char)*b)) {
            char *ea, *eb;
            unsigned long na = strtoul(a, &ea, 10), nb = strtoul(b, &eb, 10);
            if (na != nb) return na < nb ? -1 : 1;
            a = ea;
            b = eb;
        } else {
            if (*a != *b) return (unsigned char)*a < (unsigned char)*b ? -1 : 1;
            a++;
            b++;
        }
    }
    return *a ? 1 : *b ? -1 : 0;
}
