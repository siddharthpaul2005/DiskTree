// A question typed somewhere else (the Home page's Ask box) waiting for the
// Ask DiskTree page to pick it up. Kept in memory only, for this session.

let pending: string | null = null;

export function setPendingQuestion(q: string) { pending = q.trim() || null; }
export function peekPendingQuestion() { return pending; }
export function takePendingQuestion() { const q = pending; pending = null; return q; }
