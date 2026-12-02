// Optional module ABI from librime-octagram. Keep this prefix compatible with
// its rime_octagram_api.h so librime can build without the plugin.
#ifndef RIME_OCTAGRAM_API_H_
#define RIME_OCTAGRAM_API_H_

#include <rime_api.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum rime_octagram_exact_result_t {
  kRimeOctagramModelUnavailable = 0,
  kRimeOctagramNoMatch,
  kRimeOctagramMatch,
} RimeOctagramExactResult;

/* Obtain this API from the "octagram" RimeModule's get_api function. */
typedef struct rime_octagram_api_t {
  int data_size;

  /*
   * Query the entire UTF-8 text (length in bytes) in an already loaded model
   * identified by grammar/language. This call does not load a model.
   * Empty or invalid UTF-8 text does not match. On a match, weight (if
   * non-null) receives the stored log weight without scoring penalties.
   */
  RimeOctagramExactResult (*query_exact)(const char* language,
                                         const char* text,
                                         size_t length,
                                         double* weight);
} RimeOctagramApi;

#ifdef __cplusplus
}
#endif

#endif  // RIME_OCTAGRAM_API_H_
