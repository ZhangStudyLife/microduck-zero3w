import { Select, SelectContent, SelectItem, SelectList, SelectTrigger } from '@ui-sdk/react/select'
import { useEffect, useMemo, useRef, useState, type CSSProperties, type InputHTMLAttributes } from 'react'
import { GlassPopupAnchor, GlassPopupSurface, useGlassPopup } from '@/components/liquid-glass/glass-popup'
import { ChevronDownIcon } from '@/lib/icons'

type FieldInputProps = InputHTMLAttributes<HTMLInputElement> & {
  unit?: string
  wrapperClassName?: string
}

export function FieldInput({
  unit,
  wrapperClassName = 'w-full',
  className = '',
  disabled,
  ...rest
}: FieldInputProps) {
  return (
    <div
      className={`flex h-10 sm:h-9 items-center rounded-xl border border-[var(--line)] bg-[var(--field-bg)] px-3 transition-colors hover:border-[var(--line-strong)] focus-within:border-[var(--accent)] focus-within:ring-2 focus-within:ring-[var(--accent-ring)] ${
        disabled ? 'opacity-45 cursor-not-allowed' : ''
      } ${wrapperClassName}`}
    >
      <input
        disabled={disabled}
        className={`mono h-full min-w-0 flex-1 bg-transparent text-[15px] sm:text-[13px] font-medium text-[var(--text)] outline-none placeholder:text-[var(--dim)] disabled:cursor-not-allowed ${className}`}
        {...rest}
      />
      {unit && (
        <span className="mono ml-1.5 shrink-0 text-[11.5px] font-medium text-[var(--dim)] select-none">
          {unit}
        </span>
      )}
    </div>
  )
}

export interface FieldSelectOption {
  value: string
  label: string
  disabled?: boolean
  group?: string
}

export interface FieldSelectProps {
  id?: string
  name?: string
  value: string
  onValueChange: (value: string) => void
  options: FieldSelectOption[]
  placeholder?: string
  disabled?: boolean
  required?: boolean
  'aria-label'?: string
  wrapperClassName?: string
}

export function FieldSelect({
  id,
  name,
  value,
  onValueChange,
  options,
  placeholder,
  disabled,
  required,
  'aria-label': ariaLabel,
  wrapperClassName = 'w-full',
}: FieldSelectProps) {
  const popup = useGlassPopup({ matchWidth: true, tempo: 'quick' })
  const [glassActive, setGlassActive] = useState(false)
  const openRef = useRef(false)
  const settleTimerRef = useRef(0)

  const clearSettleTimer = () => {
    if (settleTimerRef.current) {
      window.clearTimeout(settleTimerRef.current)
      settleTimerRef.current = 0
    }
  }

  useEffect(() => () => clearSettleTimer(), [])

  const selected = useMemo(() => options.find((o) => o.value === value), [options, value])

  const grouped = useMemo(() => {
    const groups: { label: string | null; items: (FieldSelectOption & { index: number })[] }[] = []
    const byGroup = new Map<string | null, (FieldSelectOption & { index: number })[]>()
    options.forEach((o, index) => {
      const key = o.group ?? null
      let arr = byGroup.get(key)
      if (!arr) {
        arr = []
        byGroup.set(key, arr)
        groups.push({ label: key, items: arr })
      }
      arr.push({ ...o, index })
    })
    return groups
  }, [options])

  const handlePointerDown = () => {
    if (disabled) return
    clearSettleTimer()
    setGlassActive(true)
    const onRelease = () => {
      window.removeEventListener('pointerup', onRelease)
      window.removeEventListener('pointercancel', onRelease)
      clearSettleTimer()
      settleTimerRef.current = window.setTimeout(() => {
        if (!openRef.current) setGlassActive(false)
      }, 240)
    }
    window.addEventListener('pointerup', onRelease, { once: true })
    window.addEventListener('pointercancel', onRelease, { once: true })
  }

  const handleOpenChange = (nextOpen: boolean) => {
    openRef.current = nextOpen
    clearSettleTimer()
    if (nextOpen) {
      setGlassActive(true)
    } else {
      settleTimerRef.current = window.setTimeout(() => {
        if (!openRef.current) setGlassActive(false)
      }, 450)
    }
  }

  return (
    <div className={`relative ${wrapperClassName}`}>
      {(id || name) && (
        <select
          id={id}
          name={name}
          value={value}
          disabled={disabled}
          required={required}
          tabIndex={-1}
          aria-hidden="true"
          onChange={(e) => onValueChange(e.target.value)}
          className="pointer-events-none absolute inset-0 z-0 size-full opacity-0"
        >
          {grouped.map((g, gi) =>
            g.label ? (
              <optgroup key={`${g.label}-${gi}`} label={g.label}>
                {g.items.map((o) => (
                  <option key={o.value} value={o.value} disabled={o.disabled}>
                    {o.label}
                  </option>
                ))}
              </optgroup>
            ) : (
              g.items.map((o) => (
                <option key={o.value} value={o.value} disabled={o.disabled}>
                  {o.label}
                </option>
              ))
            ),
          )}
        </select>
      )}

      <Select
        value={value}
        onValueChange={(next: unknown) => {
          if (typeof next === 'string') onValueChange(next)
        }}
        onOpenChange={handleOpenChange}
        onOpenChangeComplete={(isOpen) => {
          openRef.current = isOpen
          if (!isOpen) {
            clearSettleTimer()
            setGlassActive(false)
          }
        }}
        placeholder={placeholder}
        disabled={disabled}
      >
        <SelectTrigger
          data-glass-host=""
          data-flat-select=""
          data-select-active={glassActive ? '' : undefined}
          aria-label={ariaLabel}
          onPointerDown={handlePointerDown}
          className="relative z-10 flex h-10 sm:h-9 w-full cursor-pointer items-center justify-between gap-2 rounded-xl border border-[var(--line)] bg-[var(--field-bg)] px-3 text-[15px] sm:text-[13px] font-medium text-[var(--text)] outline-none select-none transition-colors focus-visible:border-[var(--accent)] focus-visible:ring-2 focus-visible:ring-[var(--accent-ring)] disabled:cursor-not-allowed disabled:opacity-45"
        >
          <GlassPopupAnchor popup={popup} />
          <span className="min-w-0 flex-1 truncate text-left">
            {selected?.label ?? placeholder ?? ''}
          </span>
          <ChevronDownIcon className="size-3.5 shrink-0 text-[var(--muted)]" />
        </SelectTrigger>

        <SelectContent
          data-glass-popup=""
          data-glass-skip=""
          sideOffset={10}
          className="z-[100] rounded-2xl p-1.5 text-[13px] text-neutral-900 outline-none dark:text-white data-[glass-tone=dark]:text-white data-[glass-tone=light]:text-neutral-900"
        >
          <GlassPopupSurface popup={popup} />
          <SelectList className="max-h-72 overflow-y-auto rounded-xl outline-none">
            {grouped.map((g, gi) => (
              <div key={`${g.label ?? 'ungrouped'}-${gi}`}>
                {g.label && (
                  <div className="px-3 pt-2 pb-1 text-[11px] font-semibold text-neutral-500 select-none dark:text-neutral-400">
                    {g.label}
                  </div>
                )}
                {g.items.map((o) => (
                  <SelectItem
                    key={o.value}
                    value={o.value}
                    disabled={o.disabled}
                    style={{ '--glass-i': o.index } as CSSProperties}
                    className="relative flex h-9 cursor-pointer items-center rounded-xl px-3 font-medium outline-none select-none data-[disabled]:cursor-not-allowed data-[disabled]:opacity-40 data-[highlighted]:bg-black/8 data-[selected]:font-semibold dark:data-[highlighted]:bg-white/12"
                  >
                    <span className="truncate">{o.label}</span>
                  </SelectItem>
                ))}
              </div>
            ))}
          </SelectList>
        </SelectContent>
      </Select>
    </div>
  )
}
