import { useState } from "react";
import { DataTable } from "@/components/DataTable";
import { Panel, QueryView, Skeleton } from "@/components/layout";
import { Button } from "@/components/ui/button";
import { Input } from "@/components/ui/field";
import { usePages } from "@/hooks/queries";
import type { AuditLog } from "@/types/api";
import { dateTime } from "@/utils/format";

export function AuditSection() {
  const [text, setText] = useState("");
  const [search, setSearch] = useState("");
  // The server shows one hour unless it is told otherwise.
  const entries = usePages<AuditLog>("/audit-logs", { search, from: "2000-01-01T00:00:00Z" });
  return (
    <Panel
      flush
      title="Audit log"
      description="Who changed what. Nobody can alter or delete these entries, not even an administrator."
      actions={
        <form className="flex gap-2" onSubmit={(event) => { event.preventDefault(); setSearch(text.trim()); }}>
          <Input type="search" aria-label="Search the audit log" placeholder="User, action or target" value={text} onChange={(event) => setText(event.target.value)} />
          <Button type="submit" variant="outline">Search</Button>
        </form>
      }
    >
      <QueryView query={entries} skeleton={<Skeleton className="m-5" />} isEmpty={(list) => list.length === 0} empty="No entry matches.">
        {(list) => (
          <DataTable
            label="Audit log"
            rows={list}
            rowKey={(entry) => entry.id}
            more={entries.hasNextPage ? { load: () => void entries.fetchNextPage(), busy: entries.isFetchingNextPage } : undefined}
            columns={[
              { header: "Time", className: "whitespace-nowrap", cell: (entry) => dateTime(entry.at) },
              { header: "User", cell: (entry) => entry.user_email || "Not logged in" },
              { header: "Action", cell: (entry) => <span className={entry.succeeded ? "" : "text-critical"}>{entry.action}{!entry.succeeded && " (refused)"}</span> },
              { header: "Target", cell: (entry) => entry.target || "–" },
              { header: "From", cell: (entry) => entry.client ?? "–" },
              {
                header: "Details",
                cell: (entry) =>
                  Object.keys(entry.detail).length > 0 && (
                    <details>
                      <summary className="cursor-pointer text-action">Show</summary>
                      <pre className="mt-1 max-w-lg overflow-x-auto rounded bg-raised p-2 text-xs">{JSON.stringify(entry.detail, null, 2)}</pre>
                    </details>
                  ),
              },
            ]}
          />
        )}
      </QueryView>
    </Panel>
  );
}
