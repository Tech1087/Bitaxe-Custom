#ifndef VERSION_COMPARE_H_
#define VERSION_COMPARE_H_

/* Compares versions such as v1.2.0 and v1.2.0-rc1. A test version comes before the
 * final one. Returns less than, equal to or greater than 0. */
int version_compare(const char *a, const char *b);

#endif /* VERSION_COMPARE_H_ */
