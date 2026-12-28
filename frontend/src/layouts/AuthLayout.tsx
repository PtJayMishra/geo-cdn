import { Outlet } from "react-router";

/** The network that is behind the door: one source, several edges. */
export function AuthLayout() {
  return (
    <div className="grid min-h-dvh lg:grid-cols-[minmax(0,5fr)_minmax(0,6fr)]">
      <main className="grid place-items-center p-6">
        <div className="w-full max-w-sm">
          <Outlet />
        </div>
      </main>
      <aside className="relative hidden overflow-hidden bg-harbor text-white lg:block" aria-hidden>
        <svg viewBox="0 0 600 800" preserveAspectRatio="xMidYMid slice" className="absolute inset-0 size-full" fill="none">
          {[130, 300, 500, 670].map((y, index) => (
            <g key={y}>
              <path d={`M90 400 C300 400 260 ${y} 480 ${y}`} stroke="#8aa4ff" strokeOpacity=".4" strokeWidth={[5, 16, 10, 3][index]} />
              <path d={`M90 400 C300 400 260 ${y} 480 ${y}`} stroke="#fff" strokeWidth="2.5" strokeDasharray="2 14" strokeLinecap="round" className="delivery-flow" />
              <circle cx="480" cy={y} r="13" fill="#16233f" stroke="#fff" strokeWidth="3" />
            </g>
          ))}
          <circle cx="90" cy="400" r="24" fill="#fff" />
        </svg>
      </aside>
    </div>
  );
}
