import { useCallback, useEffect, useState } from 'react'
import { GlassStyles } from '@/components/liquid-glass'
import { TopBar, type ThemeMode } from '@/components/TopBar'
import { ThermalReadout } from '@/components/ThermalReadout'
import { TABS, type ModuleName } from '@/lib/api'
import { startView, recordTime } from '@/lib/timing'
import { usePageReady } from '@/lib/presence'
import { CamView } from '@/views/CamView'
import { GamepadView } from '@/views/GamepadView'
import { ImuView } from '@/views/ImuView'
import { TofView } from '@/views/TofView'
import { ControlView } from '@/views/ControlView'
import { VoiceView } from '@/views/VoiceView'

const TAB_IDS = new Set<string>(TABS.map((t) => t.id))

function readHashTab(): ModuleName {
  const h = window.location.hash.slice(1)
  return TAB_IDS.has(h) ? (h as ModuleName) : 'gamepad'
}

function readInitialTheme(): ThemeMode {
  try {
    return localStorage.getItem('microduck-theme') === 'dark' ? 'dark' : 'light'
  } catch {
    return document.documentElement.dataset.theme === 'dark' ? 'dark' : 'light'
  }
}

startView(readHashTab(), true)

export function App() {
  const ready = usePageReady()
  const [activeTab, setActiveTab] = useState<ModuleName>(() => readHashTab())
  const [theme, setTheme] = useState<ThemeMode>(() => readInitialTheme())
  const [linkStatus, setLinkStatus] = useState<{ label: string; online: boolean }>({
    label: '连接中',
    online: false,
  })

  useEffect(() => {
    document.documentElement.dataset.theme = theme
    try {
      localStorage.setItem('microduck-theme', theme)
    } catch {
      // ignore storage failure
    }
  }, [theme])

  useEffect(() => {
    const onHash = () => {
      const tab = readHashTab()
      startView(tab)
      setActiveTab(tab)
    }
    recordTime('interactive', 0)
    window.addEventListener('hashchange', onHash)
    return () => window.removeEventListener('hashchange', onHash)
  }, [])

  const selectTab = useCallback((tab: ModuleName) => {
    if (tab === activeTab) return
    startView(tab)
    setActiveTab(tab)
    setLinkStatus({ label: '连接中', online: false })
    window.history.replaceState(null, '', `#${tab}`)
  }, [activeTab])

  const updateLinkStatus = useCallback((label: string, online: boolean) => {
    setLinkStatus((prev) => (prev.label === label && prev.online === online ? prev : { label, online }))
  }, [])

  const toggleTheme = useCallback(() => {
    setTheme((t) => (t === 'dark' ? 'light' : 'dark'))
  }, [])

  return (
    <>
      <GlassStyles />
      <TopBar
        activeTab={activeTab}
        onSelectTab={selectTab}
        linkLabel={ready ? linkStatus.label : '连接中'}
        linkOnline={ready && linkStatus.online}
        theme={theme}
        onToggleTheme={toggleTheme}
      />
      <main className="mx-auto max-w-[1280px] px-3.5 pt-5 pb-28 md:px-6 md:pt-6 md:pb-12">
        <ThermalReadout />
        <GamepadView active={activeTab === 'gamepad'} theme={theme} onLinkStatus={updateLinkStatus} />
        <ImuView active={activeTab === 'imu'} theme={theme} onLinkStatus={updateLinkStatus} />
        <CamView active={activeTab === 'cam'} theme={theme} onLinkStatus={updateLinkStatus} />
        <VoiceView active={activeTab === 'voice'} theme={theme} onLinkStatus={updateLinkStatus} />
        {activeTab === 'control' && <ControlView onLinkStatus={updateLinkStatus} />}
        <TofView active={activeTab === 'tof'} theme={theme} onLinkStatus={updateLinkStatus} />
      </main>
    </>
  )
}
