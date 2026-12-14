import { useEffect, useState, type KeyboardEvent } from 'react'
import { GlassButton, GlassLens } from '@/components/liquid-glass'
import { TABS, type ModuleName } from '@/lib/api'
import { BrandIcon, MoonIcon, SunIcon } from '@/lib/icons'

export type ThemeMode = 'light' | 'dark'

type TopBarProps = {
  activeTab: ModuleName
  onSelectTab: (tab: ModuleName) => void
  linkLabel: string
  linkOnline: boolean
  theme: ThemeMode
  onToggleTheme: () => void
}

function detectWebGL2(): boolean {
  try {
    const reduced = typeof window.matchMedia === 'function' && window.matchMedia('(prefers-reduced-motion: reduce)').matches
    if (reduced) return false
    const c = document.createElement('canvas')
    return Boolean(c.getContext('webgl2'))
  } catch {
    return false
  }
}

export function TopBar({
  activeTab,
  onSelectTab,
  linkLabel,
  linkOnline,
  theme,
  onToggleTheme,
}: TopBarProps) {
  const [webglReady] = useState<boolean>(() => detectWebGL2())

  useEffect(() => {
    const meta = document.getElementById('theme-color-meta') as HTMLMetaElement | null
    if (meta) meta.content = theme === 'dark' ? '#080a0f' : '#eef2f8'
  }, [theme])

  const handleKeyDown = (e: KeyboardEvent<HTMLButtonElement>) => {
    if (!['ArrowLeft', 'ArrowRight', 'Home', 'End'].includes(e.key)) return
    e.preventDefault()
    const idx = TABS.findIndex((t) => t.id === activeTab)
    const nextIdx =
      e.key === 'Home'
        ? 0
        : e.key === 'End'
          ? TABS.length - 1
          : (idx + (e.key === 'ArrowLeft' ? -1 : 1) + TABS.length) % TABS.length
    const next = TABS[nextIdx].id
    onSelectTab(next)
    const nextEl = e.currentTarget.parentElement?.querySelector<HTMLButtonElement>(`[data-tab="${next}"]`)
    nextEl?.focus()
  }

  return (
    <>
      <header className="sticky top-0 z-30 border-b border-[var(--line)] bg-[var(--topbar-bg)] backdrop-blur-xl backdrop-saturate-180">
        <div className="mx-auto grid h-14 max-w-[1280px] grid-cols-[auto_1fr] items-center gap-3 px-3.5 md:h-16 md:grid-cols-[1fr_minmax(404px,auto)_1fr] md:px-6">
          <div className="inline-flex min-w-0 items-center gap-2.5 select-none">
            <span className="inline-flex size-7 shrink-0 items-center justify-center rounded-lg border border-[var(--line)] bg-[var(--surface-solid)] text-[var(--accent)] shadow-xs">
              <BrandIcon className="size-4" />
            </span>
            <span className="text-[15px] font-semibold tracking-tight text-[var(--text)]">MicroDuck</span>
          </div>

          <div className="hidden md:block" aria-hidden="true" />

          <div className="inline-flex items-center justify-self-end gap-2.5">
            <div id="active-link" className={`pill ${linkOnline ? 'live' : ''}`}>
              <span className="dot" />
              <span>{linkLabel}</span>
            </div>
            <GlassButton
              id="theme-toggle"
              size="sm"
              material="clear"
              className="w-8 !px-0"
              aria-label="切换深浅外观"
              title="切换深浅外观"
              onClick={onToggleTheme}
              icon={theme === 'dark' ? <SunIcon /> : <MoonIcon />}
            />
          </div>
        </div>
      </header>

      <nav
        id="liquid-nav"
        aria-label="模块"
        role="tablist"
        data-glass-host=""
        className={`fixed left-1/2 z-50 -translate-x-1/2 isolate inline-grid grid-cols-[repeat(5,1fr)_1.5fr] items-center rounded-full border border-[var(--line)] bg-white/55 p-1 shadow-lg backdrop-blur-xl select-none dark:bg-white/[0.08] bottom-[calc(10px+env(safe-area-inset-bottom))] w-[min(calc(100vw-16px),485px)] md:top-2.5 md:bottom-auto md:w-[485px] ${
          webglReady ? 'webgl-ready' : 'fallback-mode'
        }`}
      >
        <GlassLens value={activeTab} orientation="horizontal" />
        {TABS.map((tab) => {
          const selected = tab.id === activeTab
          return (
            <button
              key={tab.id}
              type="button"
              role="tab"
              id={`tab-${tab.id}`}
              data-tab={tab.id}
              aria-selected={selected}
              aria-controls={`page-${tab.id}`}
              tabIndex={selected ? 0 : -1}
              onClick={() => onSelectTab(tab.id)}
              onKeyDown={handleKeyDown}
              className={`relative inline-flex h-10 md:h-9 w-full cursor-pointer items-center justify-center rounded-full px-0.5 text-xs sm:text-[13.5px] font-semibold whitespace-nowrap outline-none transition-colors duration-200 [[data-glass-moving]_&]:transition-none focus-visible:ring-2 focus-visible:ring-[#3291FF] ${
                selected
                  ? 'text-neutral-900 dark:text-white [[data-glass-traveling]_&]:text-neutral-500 dark:[[data-glass-traveling]_&]:text-neutral-400'
                  : 'text-neutral-600 hover:text-neutral-950 dark:text-neutral-400 dark:hover:text-white'
              }`}
            >
              {selected && (
                <span
                  aria-hidden="true"
                  data-glass-highlight=""
                  className="absolute inset-0 rounded-full bg-white shadow-xs dark:bg-neutral-700 [[data-glass-moving]_&]:opacity-0"
                />
              )}
              <span className="relative z-20">{tab.label}</span>
            </button>
          )
        })}
      </nav>
    </>
  )
}
