import { mount, flushPromises } from '@vue/test-utils'
import { afterEach, describe, expect, it, vi } from 'vitest'

vi.mock('../../src_assets/common/assets/web/Navbar.vue', () => ({
  default: { template: '<div />' },
}))
vi.mock('../../src_assets/common/assets/web/ResourceCard.vue', () => ({
  default: { template: '<div />' },
}))

import Home from '../../src_assets/common/assets/web/Home.vue'

async function mountHome(platform, {
  controller = 'enabled',
  developmentVersion = true,
  licensed = true,
  serviceAvailable = true,
  gamepadDriver = 'virtualhid',
  permissions = [],
  lumaxVersion = '1.0.0',
  latestRelease = 'v1.0.0',
  nativeGamepadAvailable = false,
} = {}) {
  vi.stubGlobal('fetch', vi.fn(async url => {
    if (url === './api/config') {
      return { json: async () => ({ platform, controller, gamepad_driver: gamepadDriver, version: '2026.927.1200', lumax_version: lumaxVersion }) }
    }
    if (url === './api/virtual-input/status') {
      return {
        json: async () => ({
          virtualhid: { installed: true, development_version: developmentVersion, version_compatible: true, native_gamepad_available: nativeGamepadAvailable },
          vigembus: { installed: false, version_compatible: false },
        }),
      }
    }
    if (url === './api/permissions') {
      return { json: async () => ({ permissions }) }
    }
    if (url === './api/virtual-input/license') {
      return { json: async () => ({ licensed, service_available: serviceAvailable }) }
    }
    if (url === './api/logs') {
      return { text: async () => '' }
    }
    if (url === 'https://api.github.com/repos/saxlamen/Lumax/releases/latest') {
      return { json: async () => ({ tag_name: latestRelease }) }
    }
    if (url === 'https://api.github.com/repos/saxlamen/Lumax/releases') {
      return { json: async () => [{ tag_name: latestRelease, prerelease: false }] }
    }
    throw new Error(`Unexpected fetch: ${url}`)
  }))

  const wrapper = mount(Home, {
    global: {
      mocks: { $t: key => key },
      stubs: { RouterLink: true },
    },
  })
  await flushPromises()
  return wrapper
}

afterEach(() => {
  vi.unstubAllGlobals()
})

describe('development broker home notice', () => {
  it('links to permission controls when macOS is missing required access', async () => {
    const wrapper = await mountHome('macos', { permissions: [
      { id: 'screen_recording', status: 'denied', required: true, verifiable: true },
      { id: 'notifications', status: 'denied', required: false, verifiable: true },
      { id: 'local_network', status: 'on_use', required: true, verifiable: false },
    ] })
    expect(wrapper.text()).toContain('index.permissions_missing_title')
    expect(wrapper.findAll('.alert-warning a, .alert-warning router-link-stub').length).toBeGreaterThan(0)
    wrapper.unmount()
  })

  it('links to permission guidance when Windows cannot access its config directory', async () => {
    const wrapper = await mountHome('windows', { permissions: [
      { id: 'config_directory', status: 'denied', required: true, verifiable: true },
    ] })
    expect(wrapper.text()).toContain('index.permissions_missing_title')
    wrapper.unmount()
  })

  it.each(['windows', 'macos'])('shows the development card on %s', async platform => {
    const wrapper = await mountHome(platform)

    expect(fetch).toHaveBeenCalledWith('./api/virtual-input/status')
    expect(wrapper.get('.alert.my-4').text()).toContain('index.virtualhid_development_title')
    expect(wrapper.get('.alert.my-4').text()).toContain('index.virtualhid_development_desc')
    wrapper.unmount()
  })

  it('prioritizes a macOS license warning over the development card', async () => {
    const wrapper = await mountHome('macos', { licensed: false })

    expect(wrapper.get('.alert.my-4').text()).toContain('index.virtualhid_macos_license_title')
    expect(wrapper.get('.alert.my-4').text()).not.toContain('index.virtualhid_development_title')
    wrapper.unmount()
  })

  it('shows the macOS broker warning when the license service is unavailable', async () => {
    const wrapper = await mountHome('macos', { licensed: false, serviceAvailable: false })

    expect(wrapper.get('.alert.my-4').text()).toContain('index.virtualhid_broker_unavailable_title')
    expect(wrapper.get('.alert.my-4').text()).not.toContain('index.virtualhid_development_title')
    wrapper.unmount()
  })

  it('does not show a development card for a stable macOS broker', async () => {
    const wrapper = await mountHome('macos', { developmentVersion: false })

    expect(wrapper.find('.alert.my-4').exists()).toBe(false)
    wrapper.unmount()
  })

  it.each(['disabled', 'disable', 'false', 'no', 'OFF', '0', false, 0])('skips broker checks with controller set to %j', async controller => {
    const wrapper = await mountHome('windows', { controller, licensed: false })

    expect(wrapper.find('.alert.my-4').exists()).toBe(false)
    expect(fetch).not.toHaveBeenCalledWith('./api/virtual-input/status')
    expect(fetch).not.toHaveBeenCalledWith('./api/virtual-input/license')
    expect(fetch).toHaveBeenCalledWith('./api/logs')
    wrapper.unmount()
  })

  it.each([undefined, 'enabled', 'yes', '1'])('shows the Windows license warning with controller set to %s', async controller => {
    const wrapper = await mountHome('windows', { controller, licensed: false })

    expect(wrapper.get('.alert.my-4').text()).toContain('index.virtualhid_license_invalid_desc')
    wrapper.unmount()
  })

  it('does not show a broker card when gamepads are disabled', async () => {
    const wrapper = await mountHome('macos', { gamepadDriver: 'none' })

    expect(fetch).not.toHaveBeenCalledWith('./api/virtual-input/status')
    expect(fetch).not.toHaveBeenCalledWith('./api/virtual-input/license')
    expect(wrapper.find('.alert.my-4').exists()).toBe(false)
    wrapper.unmount()
  })

  it('suppresses the macOS broker warning when the native gamepad path works', async () => {
    const wrapper = await mountHome('macos', { licensed: false, nativeGamepadAvailable: true })

    expect(wrapper.text()).not.toContain('index.virtualhid_macos_license_title')
    expect(wrapper.find('.alert-warning').exists()).toBe(false)
    wrapper.unmount()
  })

  it('keeps the macOS broker warning when the native gamepad path is unavailable', async () => {
    const wrapper = await mountHome('macos', { licensed: false })

    expect(wrapper.text()).toContain('index.virtualhid_macos_license_title')
    wrapper.unmount()
  })
})

describe('version card rebase provenance', () => {
  it('heads with the Lumax version and names the Sunshine build it was rebased from', async () => {
    const wrapper = await mountHome('macos')

    expect(wrapper.find('h2').text()).toContain('1.0.0')
    expect(wrapper.find('p.text-muted').text()).toContain('2026.927.1200')
    expect(wrapper.find('p.text-muted').text()).toContain('2026-12-25')
    wrapper.unmount()
  })

  it('falls back to the rebase version when the backend omits lumax_version', async () => {
    const wrapper = await mountHome('macos', { lumaxVersion: null })

    expect(wrapper.find('h2').text()).toContain('2026.927.1200')
    expect(wrapper.find('p.text-muted').exists()).toBe(false)
    wrapper.unmount()
  })
})

describe('update checks', () => {
  it("queries this fork's releases and never upstream", async () => {
    const wrapper = await mountHome('macos')

    expect(fetch).toHaveBeenCalledWith('https://api.github.com/repos/saxlamen/Lumax/releases/latest')
    expect(fetch).toHaveBeenCalledWith('https://api.github.com/repos/saxlamen/Lumax/releases')
    expect(fetch.mock.calls.filter(([url]) => String(url).includes('SunshineStream'))).toHaveLength(0)
    wrapper.unmount()
  })

  it('offers a newer fork release when one exists', async () => {
    const wrapper = await mountHome('macos', { latestRelease: 'v1.0.1' })

    expect(wrapper.text()).toContain('index.new_stable')
    wrapper.unmount()
  })
})
