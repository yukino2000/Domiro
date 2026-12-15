export type ActionPhase = 'started' | 'ongoing' | 'completed' | 'interrupted' | 'cancelled' | 'failed';
export type ActionRecord = Record<string, unknown> & { runId: string; executionId: string; name: string; state: ActionPhase; elapsedMs: number };
export type InvokeAction = (runId: string, name: string, args: object,
  emit?: (row: ActionRecord) => void | Promise<void>, signal?: AbortSignal) => Promise<ActionRecord>;
const phases = new Set(['started', 'ongoing', 'completed', 'interrupted', 'cancelled', 'failed']);
export const isActionTerminal = (row: ActionRecord) => row.state !== 'started' && row.state !== 'ongoing';

export function actionRecord(value: unknown, runId: string, executionId: string, name: string): ActionRecord {
  if (!value || typeof value !== 'object') throw Error('Run host did not return an action record');
  const row = value as Record<string, unknown>;
  if (row.runId !== runId || row.executionId !== executionId || row.name !== name ||
      typeof row.elapsedMs !== 'number' || !Number.isSafeInteger(row.elapsedMs) || row.elapsedMs < 0 ||
      typeof row.state !== 'string' || !phases.has(row.state)) throw Error('Run host returned an invalid action record');
  return row as ActionRecord;
}

export function actionError(record: ActionRecord) {
  const reason = record.cancellation ?? (record.failure && typeof record.failure === 'object' && 'reason' in record.failure ? record.failure.reason : undefined);
  return `Run ${record.runId} action ${record.name} (${record.executionId}) ${record.state}${reason ? `: ${reason}` : ''}`;
}
