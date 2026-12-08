#ifndef QUIREWISE_DEFLATE_INFLATE_INTERNAL_H
#define QUIREWISE_DEFLATE_INFLATE_INTERNAL_H

/* Internal outcome of a bounded inflate; the public API maps it to QwStatus. */
typedef enum QwInflateOutcome {
    QW_INFLATE_ERROR = 0,
    QW_INFLATE_OK = 1,
    QW_INFLATE_OUTPUT_FULL = 2
} QwInflateOutcome;

#endif
