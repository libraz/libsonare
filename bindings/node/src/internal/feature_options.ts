import { assertIntegerType, assertIntegerValue, assertPositiveInteger } from '../validation.js';

/**
 * Option resolvers shared by more than one feature module.
 *
 * Deliberately internal, like `fft_options.ts`: the `feature_*` modules import
 * it, but the `features.js` barrel does not re-export it, so it stays out of the
 * package entry point.
 */

export function resolvePositiveIntegerOption(
  name: string,
  value: unknown,
  fallback: number,
): number {
  const resolved = value === undefined ? fallback : value;
  assertIntegerValue(resolved, name);
  assertPositiveInteger(resolved, name);
  return resolved;
}

/**
 * An integer option checked by type alone, for a field the addon reads in the
 * callee's own domain: a fraction or an out-of-domain value is refused there,
 * in that domain's text.
 */
export function resolveIntegerOption(name: string, value: unknown, fallback: number): number {
  const resolved = value === undefined ? fallback : value;
  assertIntegerType(resolved, name);
  return resolved;
}
