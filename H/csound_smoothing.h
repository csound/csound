#ifndef CSOUND_SMOOTHING_H
#define CSOUND_SMOOTHING_H

#ifdef USE_FLOAT
/* Keep the rounding steps of compensated updates in registers where possible. */
#if defined(__clang__)
#define CS_SMOOTH_ORDER \
    _Pragma("clang fp reassociate(off)") \
    _Pragma("clang fp contract(off)")
#define CS_SMOOTH_ROUND(name, expression) const cs_double name = (expression)
#elif defined(__GNUC__) && defined(__riscv_float_abi_single) && __riscv_xlen == 32
#define CS_SMOOTH_ORDER
#define CS_SMOOTH_ROUND(name, expression) \
    cs_double name = (expression); \
    __asm__ __volatile__ ("" : "+f" (name))
#else
#define CS_SMOOTH_ORDER
#define CS_SMOOTH_ROUND(name, expression) volatile cs_double name = (expression)
#endif
#endif

typedef struct {
  cs_double pole;
#ifdef USE_FLOAT
  cs_double weight;
#endif
} CS_SMOOTH_COEFF;

#ifdef USE_FLOAT
#define CS_SMOOTH_CORRECTION_FIELD cs_double correction;
#define CS_SMOOTH_RESET(p) ((p)->correction = FL(0.0))
#define CS_SMOOTH_LOAD(p) cs_double correction = (p)->correction;
#define CS_SMOOTH_STORE(p) ((p)->correction = correction)

#define CS_SMOOTH_INIT(coeff, value) do { \
    (coeff).pole = (value); \
    (coeff).weight = FL(1.0) - (value); \
  } while (0)

#define CS_SMOOTH_EXPONENT(result, log_value, time, rate) do { \
    /* Avoid overflowing the product of a long time and the sample rate. */ \
    volatile cs_double smooth_scaled_log = (log_value) / (rate); \
    (result) = smooth_scaled_log / (time); \
  } while (0)

/* Compute the smaller coefficient directly so it remains accurate even if
   the other coefficient rounds to one. */
#define CS_SMOOTH_COEFFICIENT(coeff, exponent) do { \
    const cs_double smooth_exponent = (exponent); \
    if (smooth_exponent > FL(-0.6931471805599453)) { \
      (coeff).weight = -expm1f(smooth_exponent); \
      (coeff).pole = FL(1.0) - (coeff).weight; \
    } \
    else { \
      (coeff).pole = expf(smooth_exponent); \
      (coeff).weight = FL(1.0) - (coeff).pole; \
    } \
  } while (0)

#define CS_SMOOTH_SLOPE(delta, from, to, count) do { \
    (delta).pole = ((to).pole - (from).pole) / (cs_double)(count); \
    (delta).weight = ((to).weight - (from).weight) / (cs_double)(count); \
  } while (0)

#define CS_SMOOTH_RAMP(coeff, delta) do { \
    (coeff).pole += (delta).pole; \
    (coeff).weight += (delta).weight; \
  } while (0)

/* Halve before subtracting if the distance between two finite endpoints
   overflows. This is safe when the multiplying weight is at most 0.5. */
#define CS_SMOOTH_DELTA(result, to, from, residual, weight) do { \
    const cs_double smooth_difference = (to) - (from); \
    if (LIKELY(isfinite(smooth_difference))) \
      (result) = (weight) * (smooth_difference + (residual)); \
    else { \
      CS_SMOOTH_ORDER \
      CS_SMOOTH_ROUND(smooth_half_to, (to) * FL(0.5)); \
      CS_SMOOTH_ROUND(smooth_half_from, (from) * FL(0.5)); \
      CS_SMOOTH_ROUND(smooth_half_delta, smooth_half_to - smooth_half_from); \
      CS_SMOOTH_ROUND(smooth_half_step, \
                      (weight) * (smooth_half_delta + (residual) * FL(0.5))); \
      (result) = smooth_half_step * FL(2.0); \
    } \
  } while (0)

#define CS_SMOOTH_ADVANCE(state, lost, input, coeff) do { \
    const cs_double smooth_input = (input); \
    cs_double smooth_update; \
    if ((coeff).weight > FL(0.5)) { \
      CS_SMOOTH_DELTA(smooth_update, (state), smooth_input, -(lost), (coeff).pole); \
      (state) = smooth_input + smooth_update; \
      (lost) = FL(0.0); \
    } \
    else { \
      CS_SMOOTH_ORDER \
      CS_SMOOTH_DELTA(smooth_update, smooth_input, (state), (lost), (coeff).weight); \
      /* Retain additions below one ULP, also when fast-math is enabled. */ \
      CS_SMOOTH_ROUND(smooth_step, smooth_update - (lost)); \
      CS_SMOOTH_ROUND(smooth_next, (state) + smooth_step); \
      CS_SMOOTH_ROUND(smooth_applied, smooth_next - (state)); \
      (lost) = smooth_applied - smooth_step; \
      (state) = smooth_next; \
    } \
  } while (0)

#define CS_SMOOTH_ADVANCE_STEADY(state, lost, input, coeff) \
    CS_SMOOTH_ADVANCE(state, lost, input, coeff)
#else
#define CS_SMOOTH_CORRECTION_FIELD
#define CS_SMOOTH_RESET(p) ((void) 0)
#define CS_SMOOTH_LOAD(p)
#define CS_SMOOTH_STORE(p) ((void) 0)
#define CS_SMOOTH_INIT(coeff, value) ((coeff).pole = (value))
#define CS_SMOOTH_EXPONENT(result, log_value, time, rate) \
    ((result) = (log_value) / ((time) * (rate)))
#define CS_SMOOTH_COEFFICIENT(coeff, exponent) ((coeff).pole = exp(exponent))
#define CS_SMOOTH_SLOPE(delta, from, to, count) \
    ((delta).pole = ((to).pole - (from).pole) / (count))
#define CS_SMOOTH_RAMP(coeff, delta) ((coeff).pole += (delta).pole)
#define CS_SMOOTH_ADVANCE(state, lost, input, coeff) \
    ((state) = (input) + (coeff).pole * ((state) - (input)))
#define CS_SMOOTH_ADVANCE_STEADY(state, lost, input, coeff) \
    ((state) = (coeff).pole * (state) + (1.0 - (coeff).pole) * (input))
#endif

#endif
