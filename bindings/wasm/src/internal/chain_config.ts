import type { MasteringChainConfig } from '../public_types.js';
import { refuse, refuseType } from './entry.js';
import { requireListBudget, stringifyWithinBudget } from './list_budget.js';
import { isAbsent } from './value_guards.js';

/**
 * Refuse a non-finite number at any leaf, which JSON would otherwise carry as `null`.
 * Each array is held to the list budget under `subject` before it is walked.
 */
function assertFiniteLeaves(value: unknown, path: string, subject: string): void {
  if (typeof value === 'number') {
    if (!Number.isFinite(value)) {
      throw refuse(`${path} must be finite`);
    }
  } else if (Array.isArray(value)) {
    requireListBudget(value, subject);
    value.forEach((item, i) => {
      assertFiniteLeaves(item, `${path}[${i}]`, subject);
    });
  } else if (typeof value === 'object' && value !== null) {
    for (const [key, item] of Object.entries(value)) {
      assertFiniteLeaves(item, path === '' ? key : `${path}.${key}`, subject);
    }
  }
}

/**
 * Serialize a chain config to the document the native chain reader takes. The
 * core refuses the document's content by path; a config that is not an object
 * and a non-finite number, which JSON cannot carry, are refused here. An absent
 * config is `null`, which native reads as none.
 *
 * @throws TypeError when `config` is given and is not an object
 * @param root The path the native reader roots its refusals at, which the
 *        streaming chain leaves empty because its config is the request itself.
 * @throws RangeError naming the path of a non-finite number
 */
export function chainConfigJson(field: string, config: unknown, root = field): string | null {
  if (isAbsent(config)) {
    return null;
  }
  if (typeof config !== 'object' || Array.isArray(config)) {
    throw refuseType(`${field} must be an object`);
  }
  assertFiniteLeaves(config, root, field);
  return stringifyWithinBudget({ params: config }, field);
}

/** Read a chain config document the native layer wrote, as text. */
export function chainConfigFromJson(document: string): MasteringChainConfig {
  return chainConfigFromDocument(JSON.parse(document) as { params: Record<string, unknown> });
}

/**
 * Read a parsed chain config document the native layer wrote. Its `params`
 * keys are dotted paths, which are nested here; every value is kept as written.
 */
export function chainConfigFromDocument(document: {
  params: Record<string, unknown>;
}): MasteringChainConfig {
  const { params } = document;
  const root: Record<string, unknown> = {};
  for (const [path, value] of Object.entries(params)) {
    const parts = path.split('.');
    let node = root;
    for (const part of parts.slice(0, -1)) {
      node[part] ??= {};
      node = node[part] as Record<string, unknown>;
    }
    node[parts[parts.length - 1]] = value;
  }
  return root as MasteringChainConfig;
}
