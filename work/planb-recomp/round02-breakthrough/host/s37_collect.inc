/* Included after S36Outer and s36_cur, Switch diagnostics only.
   The S36 outer writer lease protects the same lifetime as the existing fields.
   Nothing dereferences guest memory or retains arguments or script text. */
static void s37_mark(unsigned reason, unsigned live, unsigned orig, unsigned conv,
                     unsigned segs, int status)
{
    S36Outer *row37 = s36_cur();
    if (!row37 || s36_cfg_depth != 1u) return;
    row37->r37_reason = reason;
    row37->r37_live = live;
    row37->r37_orig = orig;
    row37->r37_conv = conv;
    row37->r37_segments = segs;
    row37->r37_status = status;
}

/* One call in place of two timed calls per remap. No per-lookup clock.
   The old scan group is now the combined scan + remap remainder. */
void b04_s37_lookup_note(int result37, uint32_t index37)
{
    S36Outer *row37 = s36_cur();
    if (!row37 || !s36_k920_depth) return;
    ++s36_k920[s36_k920_depth - 1u].lookup_calls;
    if (result37 == 0) ++row37->r37_slow;
    else if (result37 == 2 && index37 < 512u) ++row37->r37_hit;
    else if (result37 == 1 && index37 == 0u) ++row37->r37_empty;
    else if (result37 == 1 && index37 <= 512u) ++row37->r37_miss;
    else { ++row37->r37_invalid; return; }
    if (result37 != 0 && index37 > row37->r37_max) row37->r37_max = index37;
}

static int s37_export(FILE *stream37, const S36Outer *row37)
{
    return fprintf(stream37, ",%u,%u,%u,%u,%u,%d,%llu,%llu,%llu,%llu,%llu,%u\n",
        row37->r37_reason, row37->r37_live, row37->r37_orig, row37->r37_conv,
        row37->r37_segments, row37->r37_status,
        (unsigned long long)row37->r37_slow, (unsigned long long)row37->r37_hit,
        (unsigned long long)row37->r37_empty, (unsigned long long)row37->r37_miss,
        (unsigned long long)row37->r37_invalid, row37->r37_max);
}
