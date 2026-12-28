import { Plus, Trash2 } from "lucide-react";
import { useState } from "react";
import { Link } from "react-router";
import { PageHeader, Panel, QueryView, Skeleton } from "@/components/layout";
import { SaveBar } from "@/components/SaveBar";
import { Button } from "@/components/ui/button";
import { Checkbox, Field, Input, Toggle } from "@/components/ui/field";
import { useAuth } from "@/context/auth";
import { change, useCdnConfig, useChange } from "@/hooks/queries";
import { useDraft } from "@/hooks/useDraft";
import type { CdnConfig } from "@/types/api";

const METHODS: CdnConfig["allowed_methods"] = ["GET", "HEAD", "POST", "PUT", "PATCH", "DELETE", "OPTIONS"];

export default function Configuration() {
  const { can } = useAuth();
  const config = useCdnConfig();
  const state = useDraft(config.data);
  const { draft, update, problems } = state;
  const [domain, setDomain] = useState("");
  const readOnly = !can("config.write");
  const save = useChange((input: CdnConfig) => change<CdnConfig>("PUT", "/config", input), {
    outdated: ["/config", "/cache/config", "/loadbalancer/config"],
    done: "Configuration is changed",
    silent: true,
  });
  const addDomain = () => {
    const name = domain.trim().toLowerCase();
    if (draft && name && !draft.domains.includes(name)) update({ domains: [...draft.domains, name] });
    setDomain("");
  };
  return (
    <>
      <PageHeader
        title="Configuration"
        description={<>What the CDN accepts and how it answers. Lifetimes of files are set under <Link className="text-action underline" to="/cache">Cache</Link>, servers under <Link className="text-action underline" to="/origins">Origins</Link>.</>}
      />
      <QueryView query={{ ...config, data: draft }} skeleton={<Skeleton className="h-96" />}>
        {(current) => (
          <div className="grid items-start gap-5 xl:grid-cols-2">
            <Panel title="Domains" description={current.domains.length === 0 ? "The CDN answers for every host name. Add names to answer only for those." : "Requests for other host names are refused with 421."}>
              <ul className="mb-3 grid gap-1">
                {current.domains.map((name) => (
                  <li key={name} className="flex items-center justify-between rounded-md bg-raised py-1 pr-1 pl-3">
                    {name}
                    {!readOnly && <Button variant="ghost" size="icon" aria-label={`Remove ${name}`} onClick={() => update({ domains: current.domains.filter((other) => other !== name) })}><Trash2 /></Button>}
                  </li>
                ))}
              </ul>
              {!readOnly && (
                <form className="flex items-end gap-2" onSubmit={(event) => { event.preventDefault(); addDomain(); }}>
                  <Field label="Host name" className="flex-1" error={problems.domains}><Input value={domain} placeholder="www.example.com" onChange={(event) => setDomain(event.target.value)} /></Field>
                  <Button type="submit" variant="outline">Add</Button>
                </form>
              )}
            </Panel>

            <Panel title="HTTPS and compression">
              <div className="grid gap-5">
                <Toggle label="Send visitors from HTTP to HTTPS" hint="Needs a certificate that browsers accept." checked={current.redirect_to_https} disabled={readOnly} onChange={(redirect_to_https) => update({ redirect_to_https })} />
                <Toggle label="Compress with Brotli" checked={current.compression.brotli} disabled={readOnly} onChange={(brotli) => update({ compression: { ...current.compression, brotli } })} />
                <Toggle label="Compress with gzip" hint="For older clients." checked={current.compression.gzip} disabled={readOnly} onChange={(gzip) => update({ compression: { ...current.compression, gzip } })} />
                <Field label="Compress texts from (bytes)" error={problems["compression.min_bytes"]} className="max-w-56">
                  <Input type="number" min={1} disabled={readOnly} value={current.compression.min_bytes || ""} onChange={(event) => update({ compression: { ...current.compression, min_bytes: Number(event.target.value) } })} />
                </Field>
              </div>
            </Panel>

            <Panel title="Extra headers" description="Sent with every answer that comes from an edge.">
              <ul className="grid gap-3">
                {current.response_headers.map((header, index) => {
                  const set = (part: Partial<typeof header>) => update({ response_headers: current.response_headers.map((old, i) => (i === index ? { ...old, ...part } : old)) });
                  return (
                    <li key={index} className="flex items-end gap-2">
                      <Field label="Name" className="flex-1"><Input disabled={readOnly} value={header.name} onChange={(event) => set({ name: event.target.value })} /></Field>
                      <Field label="Value" className="flex-2"><Input disabled={readOnly} value={header.value} onChange={(event) => set({ value: event.target.value })} /></Field>
                      {!readOnly && <Button variant="ghost" size="icon" aria-label={`Remove header ${header.name || index + 1}`} onClick={() => update({ response_headers: current.response_headers.filter((_, i) => i !== index) })}><Trash2 /></Button>}
                    </li>
                  );
                })}
              </ul>
              {problems.response_headers && <p role="alert" className="mt-2 text-sm text-critical">{problems.response_headers}</p>}
              {!readOnly && (
                <Button variant="outline" size="sm" className="mt-3" onClick={() => update({ response_headers: [...current.response_headers, { name: "", value: "" }] })}>
                  <Plus aria-hidden />
                  Add header
                </Button>
              )}
            </Panel>

            <Panel title="Requests">
              <fieldset>
                <legend className="mb-2 text-sm font-medium">Allowed methods</legend>
                <div className="flex flex-wrap gap-x-5 gap-y-2">
                  {METHODS.map((method) => (
                    <Checkbox key={method} label={method} disabled={readOnly} checked={current.allowed_methods.includes(method)} onChange={(on) => update({ allowed_methods: METHODS.filter((other) => (other === method ? on : current.allowed_methods.includes(other))) })} />
                  ))}
                </div>
                {problems.allowed_methods && <p role="alert" className="mt-2 text-sm text-critical">{problems.allowed_methods}</p>}
              </fieldset>
              <div className="mt-5 grid gap-4 sm:grid-cols-2">
                <Field label="Requests per second and visitor" hint="0 means no limit" error={problems["rate_limit.requests_per_second"]}>
                  <Input type="number" min={0} disabled={readOnly} value={current.rate_limit.requests_per_second} onChange={(event) => update({ rate_limit: { ...current.rate_limit, requests_per_second: Number(event.target.value) } })} />
                </Field>
                <Field label="At once after a pause" error={problems["rate_limit.burst"]}>
                  <Input type="number" min={1} disabled={readOnly} value={current.rate_limit.burst || ""} onChange={(event) => update({ rate_limit: { ...current.rate_limit, burst: Number(event.target.value) } })} />
                </Field>
              </div>
            </Panel>
          </div>
        )}
      </QueryView>
      <SaveBar state={state} effect="The router and all edges take over the settings within a second." onReload={() => config.refetch()} onSave={() => save.mutateAsync(draft!).then(state.succeeded, state.failed)} />
    </>
  );
}
