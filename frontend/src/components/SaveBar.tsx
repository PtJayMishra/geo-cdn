import type { useDraft } from "@/hooks/useDraft";
import { useRollout } from "@/hooks/queries";
import { Button } from "@/components/ui/button";
import { ConfirmDialog } from "@/components/ui/dialog";
import { useState } from "react";

interface Props {
  state: Pick<ReturnType<typeof useDraft>, "changed" | "conflict" | "problems" | "reset">;
  /** What the change does to visitors. */
  effect: string;
  onSave: () => Promise<unknown>;
  /** Loads the settings of somebody else, giving up one's own changes. */
  onReload: () => Promise<unknown>;
}

/** Stays in sight while there are unsaved changes, and says what the last save has done. */
export function SaveBar({ state, effect, onSave, onReload }: Props) {
  const [asking, setAsking] = useState(false);
  const problems = Object.entries(state.problems);
  return (
    <>
      <Rollout />
      {state.changed && (
        <div className="sticky bottom-4 z-10 mt-6 rounded-lg border border-action bg-panel p-4 shadow-xl">
          <div className="flex flex-wrap items-center justify-between gap-3">
            <p className="font-medium">{state.conflict ? "Somebody else has changed these settings meanwhile." : "You have unsaved changes."}</p>
            <div className="flex gap-2">
              {state.conflict ? (
                <Button onClick={() => void onReload().then(state.reset)}>Load their version</Button>
              ) : (
                <>
                  <Button variant="outline" onClick={state.reset}>Discard</Button>
                  <Button onClick={() => setAsking(true)}>Save changes</Button>
                </>
              )}
            </div>
          </div>
          {problems.length > 0 && (
            <ul role="alert" className="mt-3 list-disc pl-5 text-sm text-critical">
              {problems.map(([field, problem]) => <li key={field}>{field.replaceAll("_", " ")}: {problem}</li>)}
            </ul>
          )}
        </div>
      )}
      <ConfirmDialog open={asking} onClose={() => setAsking(false)} title="Save changes?" effect={effect} action="Save changes" danger={false} onConfirm={async () => {
        await onSave().catch(() => {});  // Reported in the bar.
      }} />
    </>
  );
}

function Rollout() {
  const { data } = useRollout();
  const waiting = data?.nodes.filter((node) => node.version !== data.version) ?? [];
  if (waiting.length === 0) return null;
  return (
    <ul role="status" className="mt-5 rounded-md border border-warning-mark/50 bg-panel px-4 py-3 text-sm">
      {waiting.map((node) => (
        <li key={node.name}>
          <strong className="font-semibold">{node.name}</strong>{" "}
          {node.error ? `does not accept the settings: ${node.error}` : node.version === null ? "cannot be reached. It gets the settings when it is back." : "is taking over the settings."}
        </li>
      ))}
    </ul>
  );
}
