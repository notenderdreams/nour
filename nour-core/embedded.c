#include "embedded.h"
#include "nour_header.h"

// nour_header.h defines its arrays, so this is the one file that may include it.

StrView embedded_nour_h(void)
{
	return sv_new((const char *)include_nour_h, include_nour_h_len);
}

StrView embedded_test_h(void)
{
	return sv_new((const char *)include_nour_test_h, include_nour_test_h_len);
}
