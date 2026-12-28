import { DataTable } from "@/components/DataTable";
import { Panel, QueryView, Skeleton } from "@/components/layout";
import { StateBadge } from "@/components/StateBadge";
import { useSystemStatus } from "@/hooks/queries";

const KINDS = { router: "Router", edge: "Edge", origin: "Origin", api: "Management", database: "Database", redis: "Session store" };

export function SystemSection() {
  const parts = useSystemStatus();
  return (
    <Panel flush title="System" description="Every part this installation consists of.">
      <QueryView query={parts} skeleton={<Skeleton className="m-5" />}>
        {(list) => (
          <DataTable
            label="System"
            rows={list}
            rowKey={(part) => `${part.kind}${part.name}`}
            columns={[
              { header: "Name", cell: (part) => <span className="font-medium">{part.name}</span> },
              { header: "Task", cell: (part) => KINDS[part.kind] },
              { header: "State", cell: (part) => <StateBadge state={part.state} /> },
              { header: "Details", cell: (part) => part.detail || "–" },
            ]}
          />
        )}
      </QueryView>
    </Panel>
  );
}
