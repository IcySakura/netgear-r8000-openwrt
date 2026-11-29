'use strict';
'require view';
'require dom';
'require fs';
'require ui';
'require poll';
'require form';

var CMD = '/usr/sbin/r8000-ota';

/* Releases and history entries shown before "Show more" */
var SHOWN = 5;

var busyStates = [ 'checking', 'downloading', 'verifying', 'flashing' ];

var css = '\
.ota { display: grid; gap: 16px; margin-bottom: 16px; }\
.ota-cards { display: flex; flex-wrap: wrap; gap: 16px; }\
.ota-cards > .cbi-section { flex: 1 1 220px; min-width: 0; margin: 0; }\
.ota .cbi-section { margin-bottom: 0; }\
.ota-card small { display: block; color: var(--text-color-medium, #6b7280); overflow-wrap: anywhere; }\
.ota-card strong { display: block; font-size: 20px; line-height: 1.25; margin: 2px 0 4px; overflow-wrap: anywhere; }\
.ota-card .btn { margin-top: 10px; }\
.ota-head { display: flex; flex-wrap: wrap; align-items: baseline; justify-content: space-between; gap: 8px; }\
.ota-head h3 { margin: 0; }\
.ota-head small { color: var(--text-color-medium, #6b7280); }\
.ota-list { list-style: none; margin: 8px 0 0; padding: 0; }\
.ota-list > li { display: flex; flex-wrap: wrap; align-items: center; gap: 6px 12px; padding: 10px 0; border-top: 1px solid var(--border-color-medium, rgba(0, 0, 0, .12)); }\
.ota-list > li:first-child { border-top: 0; }\
.ota-main { flex: 1 1 240px; min-width: 0; }\
.ota-main > a, .ota-main > b { font-weight: 600; overflow-wrap: anywhere; }\
.ota-main .label { margin-left: 6px; vertical-align: middle; }\
.ota-meta { display: block; font-size: 12.5px; color: var(--text-color-medium, #6b7280); }\
.ota-actions { display: flex; flex-wrap: wrap; gap: 6px; }\
.ota-more { margin-top: 6px; }\
.ota-progress { height: 6px; margin-top: 10px; border-radius: 3px; overflow: hidden; background: var(--border-color-medium, rgba(0, 0, 0, .12)); }\
.ota-progress > i { display: block; height: 100%; background: var(--primary-color-high, #1976d2); transition: width .5s; }\
.ota-modal h5 { margin: 14px 0 6px; }\
.ota-chips { display: flex; flex-wrap: wrap; gap: 6px; margin: 6px 0 10px; }\
.ota-pkghead { display: flex; flex-wrap: wrap; align-items: center; justify-content: space-between; gap: 8px; margin: 14px 0 6px; }\
.ota-pkghead h5 { margin: 0; }\
.ota-pkghead input { flex: 0 1 220px; min-width: 0; }\
.ota-group { border-top: 1px solid var(--border-color-medium, rgba(0, 0, 0, .12)); }\
.ota-group > summary { cursor: pointer; padding: 8px 0; font-weight: 600; }\
.ota-group > summary small { font-weight: normal; color: var(--text-color-medium, #6b7280); margin-left: 6px; }\
.ota-pkgs { list-style: none; margin: 0 0 10px; padding: 0; font-size: 13px; }\
.ota-pkgs > li { display: flex; flex-wrap: wrap; justify-content: space-between; gap: 0 16px; padding: 3px 0; }\
.ota-pkgs > li > :first-child { overflow-wrap: anywhere; }\
.ota-pkgs > li > :last-child { margin-left: auto; text-align: right; color: var(--text-color-medium, #6b7280); overflow-wrap: anywhere; }\
.ota-pkgs .label { margin-left: 6px; }\
.ota-confirm ul { margin: 6px 0 12px 18px; }\
.ota-confirm > .ota-group { border-bottom: 1px solid var(--border-color-medium, rgba(0, 0, 0, .12)); margin-bottom: 12px; }\
';

function ota(cmd, arg) {
	return fs.exec(CMD, arg ? [ cmd, arg ] : [ cmd ]).then(function(res) {
		if (res.code !== 0)
			throw new Error((res.stderr || '').replace(/^r8000-ota: /, '').trim() ||
				_('r8000-ota %s failed').format(cmd));
		try { return JSON.parse(res.stdout); }
		catch (e) { return res.stdout; }
	});
}

function toDate(d) {
	var t = (typeof(d) == 'number') ? new Date(d * 1000) : new Date(d || NaN);
	return isNaN(t.getTime()) ? null : t;
}

function fmtDate(d) {
	var t = toDate(d);
	return t ? t.toLocaleString([], { dateStyle: 'medium', timeStyle: 'short' }) : '?';
}

function ago(d) {
	var t = toDate(d), s;

	if (!t)
		return '';
	s = Math.max(0, Math.floor((Date.now() - t.getTime()) / 1000));
	if (s < 3600)
		return _('%d min ago').format(Math.max(1, Math.floor(s / 60)));
	if (s < 86400)
		return _('%d h ago').format(Math.floor(s / 3600));
	if (s < 172800)
		return _('yesterday');
	return _('%d days ago').format(Math.floor(s / 86400));
}

function link(href, text) {
	return E('a', { 'href': href, 'target': '_blank', 'rel': 'noreferrer' }, text);
}

function badge(text, kind) {
	return E('span', { 'class': 'label ' + (kind || '') }, text);
}

function card(title, value, sub, extra) {
	return E('div', { 'class': 'cbi-section ota-card' }, [
		E('small', {}, title),
		E('strong', {}, value)
	].concat((sub || []).filter(function(s) { return s; }).map(function(s) {
		return E('small', {}, s);
	}), extra || []));
}

function section(title, note, body) {
	return E('div', { 'class': 'cbi-section' }, [
		E('div', { 'class': 'ota-head' }, [ E('h3', {}, title), note || '' ])
	].concat(body));
}

function foldList(items, open, onToggle, moreText) {
	var nodes = [ E('ul', { 'class': 'ota-list' }, open ? items : items.slice(0, SHOWN)) ];

	if (items.length > SHOWN)
		nodes.push(E('button', {
			'class': 'btn cbi-button cbi-button-neutral ota-more',
			'click': onToggle
		}, open ? _('Show fewer') : moreText.format(items.length - SHOWN)));
	return nodes;
}

function count(n, one, many) {
	return (n == 1 ? one : many).format(n);
}

function changeChips(d) {
	return E('div', { 'class': 'ota-chips' }, [
		badge(d.sources.length ? count(d.sources.length, _('%d source changed'), _('%d sources changed')) : _('same sources')),
		badge(_('%d updated').format(d.updated.length), d.updated.length ? 'notice' : ''),
		d.added.length ? badge(_('%d added').format(d.added.length), 'success') : '',
		d.removed.length ? badge(_('%d removed').format(d.removed.length), 'warning') : ''
	]);
}

function pkgItem(p) {
	var text = p.from == null ? _('%s (new)').format(p.to) : p.to == null ? p.from : '%s → %s'.format(p.from, p.to);

	return E('li', { 'data-name': p.name }, [
		E('span', {}, [ E('code', {}, p.name), p.by_hand ? badge(_('installed by hand'), 'warning') : '' ]),
		E('span', {}, text)
	]);
}

function sourceItem(c) {
	var change = c.from ? '%s → %s'.format(c.from, c.to) : _('new (%s)').format(c.to);

	return E('li', {}, [
		E('span', {}, c.release && c.release_url ? [ c.name, ' (', link(c.release_url, c.release), ')' ] : c.name),
		E('span', {}, c.url ? link(c.url, change) : change)
	]);
}

function group(title, items, open, render) {
	if (!items.length)
		return '';

	return E('details', { 'class': 'ota-group', 'open': open ? '' : null, 'data-open': open ? '1' : null }, [
		E('summary', {}, [ title, E('small', {}, String(items.length)) ]),
		E('ul', { 'class': 'ota-pkgs' }, items.map(render || pkgItem))
	]);
}

function filterPackages(root, text) {
	var q = text.trim().toLowerCase();

	root.querySelectorAll('details.ota-group').forEach(function(g) {
		var shown = 0;

		g.querySelectorAll('li[data-name]').forEach(function(li) {
			var hit = !q || li.getAttribute('data-name').toLowerCase().indexOf(q) >= 0;
			li.style.display = hit ? '' : 'none';
			shown += hit;
		});
		g.style.display = shown ? '' : 'none';
		g.open = q ? shown > 0 : g.hasAttribute('data-open');
	});
}

function byHand(d) {
	return d.removed.filter(function(p) { return p.by_hand; });
}

function byHandWarning(d) {
	var hand = byHand(d);

	return hand.length ? E('p', { 'class': 'alert-message warning' },
		_('Installed by hand on this router and not part of this release, so they will be gone after installing it: %s. Add them to your build profile to keep them.')
			.format(hand.map(function(p) { return p.name; }).join(', '))) : '';
}

function renderDetails(d, inner) {
	var nodes = [], key, groups, total;

	if (!d.available)
		return [ E('p', {}, [ _('This release carries no version information (it predates it).'), ' ',
			link(d.url, _('Read its release notes on GitHub.')) ]) ];

	if (d.compared_with == 'unknown')
		nodes.push(E('p', {}, _('The running firmware predates version tracking: the sources below are those of the release, and its packages are compared with the ones installed now.')));

	if (!inner)
		nodes.push(changeChips(d), byHandWarning(d));

	if (d.sources.length)
		nodes.push(group(_('Sources'), d.sources, true, sourceItem));
	else
		nodes.push(E('p', {}, _('Built from the same sources as the running firmware.')));

	key = d.updated.concat(d.added).filter(function(p) { return p.key; });
	total = d.updated.length + d.added.length + d.removed.length;
	groups = E('div', {}, [
		group(_('Main packages'), key, true),
		group(_('Other updated packages'), d.updated.filter(function(p) { return !p.key; }), false),
		group(_('Added packages'), d.added.filter(function(p) { return !p.key; }), false),
		group(_('Removed packages'), d.removed, false)
	]);

	if (total) {
		nodes.push(E('div', { 'class': 'ota-pkghead' }, [
			E('h5', {}, _('Packages')),
			total > 10 ? E('input', {
				'type': 'search',
				'class': 'cbi-input-text',
				'placeholder': _('Filter packages'),
				'input': function(ev) { filterPackages(groups, ev.target.value); }
			}) : ''
		]), groups);
	}
	else
		nodes.push(E('p', {}, _('No package changes.')));

	nodes.push(E('p', {}, link(d.url, _('Release notes on GitHub'))));
	return nodes;
}

return view.extend({
	load: function() {
		return ota('status').catch(function(e) { return { error: e.message }; });
	},

	awaitReboot: function(title, text) {
		ui.showModal(title, [
			E('p', { 'class': 'spinning' }, text)
		]);
		window.setTimeout(function() { ui.awaitReconnect(); }, 15000);
	},

	handleCheck: function(ev) {
		this.releases = null;
		this.listError = null;
		this.checking = true;
		this.renderAll();
		return ota('list').then(L.bind(function(list) {
			this.releases = list;
		}, this)).catch(L.bind(function(e) {
			this.listError = e.message;
		}, this)).then(L.bind(function() {
			this.checking = false;
			this.renderAll();
		}, this));
	},

	handleDetails: function(rel, ev) {
		var title = _('%s compared to this firmware').format(rel.tag),
		    repo = this.releases ? this.releases.repo : null,
		    close = E('div', { 'class': 'right' }, [
			E('button', { 'class': 'btn', 'click': ui.hideModal }, _('Close')), ' ',
			rel.relation != 'installed' && repo && !this.blocked() ? E('button', {
				'class': 'btn important ' + (rel.relation == 'newer' ? 'cbi-button-action' : 'cbi-button-neutral'),
				'click': ui.createHandlerFn(this, 'handleUpdate', rel, repo)
			}, _('Install…')) : ''
		    ]);

		ui.showModal(title, [ E('p', { 'class': 'spinning' }, _('Comparing…')) ]);
		return ota('details', rel.tag).then(function(d) {
			ui.showModal(title, [ E('div', { 'class': 'ota-modal' }, renderDetails(d)), close ]);
		}).catch(function(e) {
			ui.showModal(title, [ E('p', { 'class': 'alert-message warning' }, e.message), close ]);
		});
	},

	handleUpdate: function(rel, repo, ev) {
		ui.showModal(_('Install %s?').format(rel.tag), [ E('p', { 'class': 'spinning' }, _('Comparing with this firmware…')) ]);
		return ota('details', rel.tag).catch(function() { return null; }).then(L.bind(function(d) {
			this.confirmUpdate(rel, repo, d);
		}, this));
	},

	confirmUpdate: function(rel, repo, details) {
		var older = rel.relation == 'older',
		    known = details && details.available;

		ui.showModal(_('Install %s?').format(rel.tag), [ E('div', { 'class': 'ota-modal ota-confirm' }, [
			older ? E('p', { 'class': 'alert-message warning' },
				_('This release is older than the installed firmware. Your current settings are kept and may include options the older firmware does not know; this is usually harmless, but not guaranteed.')) : '',
			known ? byHandWarning(details) : '',
			known ? changeChips(details) : '',
			known ? E('details', { 'class': 'ota-group' }, [
				E('summary', {}, _('All changes')),
				E('div', {}, renderDetails(details, true))
			]) : E('p', {}, [ details ? _('This release carries no version information.') : _('Could not compare this release with the running firmware.'), ' ',
				link(rel.url, _('Release notes on GitHub')) ]),
			E('ul', {}, [
				E('li', {}, _('%s (%1024.2mB) is downloaded from %s, verified against sha256sums%s, checked with sysupgrade -T, and flashed.').format(
					rel.image, rel.size, repo, rel.signed ? _(' and usign') : '')),
				E('li', {}, _('The router reboots into the new firmware, which takes 1–2 minutes. Do not power it off while flashing.')),
				E('li', {}, _('Your configuration (and files listed in /etc/sysupgrade.conf) is kept; packages installed by hand with apk are not.'))
			]),
			E('div', { 'class': 'right' }, [
				E('button', { 'class': 'btn', 'click': ui.hideModal }, _('Cancel')), ' ',
				E('button', {
					'class': 'btn important ' + (older ? 'cbi-button-negative' : 'cbi-button-action'),
					'click': ui.createHandlerFn(this, function() {
						ui.hideModal();
						this.installing = rel;
						return ota('start', rel.tag).then(L.bind(this.refresh, this)).catch(function(e) {
							ui.addNotification(null, E('p', {}, e.message), 'danger');
						});
					})
				}, older ? _('Install older release') : _('Install'))
			])
		]) ]);
	},

	refresh: function() {
		return ota('status').then(L.bind(function(st) {
			this.status = st;
			this.renderAll();
		}, this)).catch(function() {});
	},

	blocked: function() {
		var st = this.status || {};
		return st.job && busyStates.indexOf(st.job.state) >= 0;
	},

	renderUpdateCard: function(st) {
		var job = st.job || {}, list = this.releases, newest, text, pct;

		if (busyStates.indexOf(job.state) >= 0) {
			text = {
				checking: _('Looking up the release…'),
				downloading: _('Downloading…'),
				verifying: _('Verifying…'),
				flashing: _('Writing the firmware…')
			}[job.state];

			if (job.state == 'downloading' && job.received && this.installing && this.installing.size)
				pct = Math.min(100, Math.floor(job.received * 100 / this.installing.size));

			if (job.state == 'flashing' && !this.rebooting) {
				this.rebooting = true;
				this.awaitReboot(_('Installing…'), _('The new firmware is being written. The router will reboot and this page will reconnect when it is back (1–2 minutes).'));
			}

			return card(_('Update'), E('span', { 'class': 'spinning' }, pct != null ? '%s %d%%'.format(text, pct) : text),
				[ this.installing ? this.installing.tag : null, job.message ],
				pct != null ? [ E('div', { 'class': 'ota-progress' }, E('i', { 'style': 'width:%d%%'.format(pct) })) ] : []);
		}

		if (job.state == 'error')
			return card(_('Update'), _('The update failed'), [ job.message ],
				[ E('button', { 'class': 'btn cbi-button cbi-button-neutral', 'click': ui.createHandlerFn(this, 'handleCheck') }, _('Check again')) ]);

		if (this.checking)
			return card(_('Updates'), E('span', { 'class': 'spinning' }, _('Checking…')));

		if (this.listError)
			return card(_('Updates'), _('Could not check'), [ this.listError ],
				[ E('button', { 'class': 'btn cbi-button cbi-button-neutral', 'click': ui.createHandlerFn(this, 'handleCheck') }, _('Try again')) ]);

		if (!list || !list.releases.length)
			return card(_('Updates'), _('No releases'), [ list ? _('Nothing on the %s channel for profile %s.').format(list.channel, list.profile) : null ]);

		newest = list.releases[0];
		if (newest.relation != 'newer')
			return card(_('Updates'), _('Up to date'),
				[ _('No newer %s release').format(list.channel == 'stable' ? _('stable') : _('testing')) ]);

		return card(_('Update available'), newest.tag, [ '%s · %s'.format(fmtDate(newest.date), ago(newest.date)) ], [
			E('div', { 'class': 'ota-actions' }, [
				E('button', {
					'class': 'btn cbi-button cbi-button-neutral',
					'click': ui.createHandlerFn(this, 'handleDetails', newest)
				}, _("What's new")),
				E('button', {
					'class': 'btn cbi-button cbi-button-action important',
					'disabled': this.blocked() ? true : null,
					'click': ui.createHandlerFn(this, 'handleUpdate', newest, list.repo)
				}, _('Install'))
			])
		]);
	},

	renderRelease: function(rel, repo) {
		var labels = [];

		if (rel.relation == 'installed')
			labels.push(badge(_('installed'), 'notice'));
		else if (rel.relation == 'newer')
			labels.push(badge(_('newer'), 'success'));
		if (!rel.signed)
			labels.push(badge(_('unsigned'), 'warning'));

		return E('li', {}, [
			E('div', { 'class': 'ota-main' }, [ link(rel.url, rel.tag) ].concat(labels, [
				E('span', { 'class': 'ota-meta' }, [ fmtDate(rel.date), ' · ', ago(rel.date), ' · ',
					rel.channel == 'stable' ? _('stable') : _('testing') ])
			])),
			rel.relation == 'installed' ? '' : E('div', { 'class': 'ota-actions' }, [
				E('button', {
					'class': 'btn cbi-button cbi-button-neutral',
					'click': ui.createHandlerFn(this, 'handleDetails', rel)
				}, _("What's new")),
				E('button', {
					'class': 'btn cbi-button ' + (rel.relation == 'newer' ? 'cbi-button-action important' : 'cbi-button-neutral'),
					'disabled': this.blocked() ? true : null,
					'click': ui.createHandlerFn(this, 'handleUpdate', rel, repo)
				}, _('Install'))
			])
		]);
	},

	renderReleases: function() {
		var list = this.releases, refresh, body;

		refresh = E('button', {
			'class': 'btn cbi-button cbi-button-neutral',
			'disabled': this.checking ? true : null,
			'click': ui.createHandlerFn(this, 'handleCheck')
		}, _('Check again'));

		if (this.checking)
			body = [ E('p', { 'class': 'spinning' }, _('Looking up releases…')) ];
		else if (this.listError)
			body = [ E('p', { 'class': 'alert-message warning' }, this.listError) ];
		else if (!list)
			body = [];
		else if (!list.releases.length)
			body = [ E('p', { 'class': 'alert-message warning' },
				list.channel == 'stable'
					? _('%s has no stable release for profile %s yet. Switch the channel to "testing" below to see test releases.').format(list.repo, list.profile)
					: _('%s has no release for profile %s.').format(list.repo, list.profile)) ];
		else
			body = foldList(list.releases.map(L.bind(function(rel) { return this.renderRelease(rel, list.repo); }, this)),
				this.allReleases, L.bind(function() { this.allReleases = !this.allReleases; this.renderAll(); }, this),
				_('Show %d older releases'));

		if (list && list.releases.length && this.blocked())
			body.unshift(E('p', {}, _('Wait for the running update to finish before installing another one.')));

		return section(_('Releases'), E('div', { 'class': 'ota-actions' }, [
			list && list.releases.length ? E('small', {}, _('%d on the %s channel, newest first').format(list.releases.length,
				list.channel == 'stable' ? _('stable') : _('testing'))) : '',
			refresh
		]), body);
	},

	renderHistory: function(history) {
		if (!history || !history.length)
			return '';

		return section(_('Update history'), '', foldList(history.map(function(h) {
			return E('li', {}, E('div', { 'class': 'ota-main' }, [
				E('span', {}, h.text),
				E('span', { 'class': 'ota-meta' }, [ fmtDate(h.time), ' · ', ago(h.time) ])
			]));
		}), this.allHistory, L.bind(function() { this.allHistory = !this.allHistory; this.renderAll(); }, this),
			_('Show %d earlier events')));
	},

	renderAll: function() {
		var st = this.status || {}, inst, repo, channel;

		if (st.error) {
			dom.content(this.mainNode, E('p', { 'class': 'alert-message warning' }, st.error));
			return;
		}

		inst = st.installed || {};
		repo = st.repo;
		channel = this.releases ? this.releases.channel : null;

		dom.content(this.mainNode, [
			E('div', { 'class': 'ota-cards' }, [
				card(_('Installed firmware'), inst.tag || _('Local build'), [
					'%s · %s'.format(inst.profile || '?', fmtDate(inst.date)),
					_('Commit %s').format(inst.commit ? inst.commit.substring(0, 7) : '?')
				]),
				this.renderUpdateCard(st),
				card(_('Update source'), repo ? link('https://github.com/%s/releases'.format(repo), repo.replace(/^.*\//, '')) : _('None'), [
					repo ? repo.replace(/\/.*$/, '') : _('Set a release repository below'),
					channel ? _('%s channel').format(channel == 'stable' ? _('Stable') : _('Testing')) : null,
					repo ? link('https://github.com/%s/commits'.format(repo), _('Change history')) : null
				])
			]),
			this.renderReleases(),
			this.renderHistory(st.history)
		]);
	},

	render: function(status) {
		var m, s, o;

		if (!document.querySelector('style[data-ota]'))
			document.head.appendChild(E('style', { 'data-ota': '' }, css));

		m = new form.Map('r8000-ota');
		s = m.section(form.NamedSection, 'main', 'ota', _('Settings'));

		o = s.option(form.Value, 'repo', _('Release repository'),
			_('GitHub repository (owner/name) whose releases are installed. Empty: the one that built this firmware.'));
		o.placeholder = (status.installed || {}).repo || '';

		o = s.option(form.ListValue, 'channel', _('Channel'),
			_('Stable: releases the repository has marked as stable. Testing: every release, including automatic builds.'));
		o.value('stable', _('Stable'));
		o.value('testing', _('Testing'));

		o = s.option(form.Flag, 'notify', _('Update notice'),
			_('Show a notice on the Dashboard when a newer release is out. Looked up when the Dashboard opens, at most every 6 hours.'));
		o.default = '1';

		o = s.option(form.Value, 'pubkey', _('Signing key'),
			_('usign public key file used to verify sha256sums.sig when a release is signed.'));
		o.datatype = 'file';

		o = s.option(form.Flag, 'allow_unsigned', _('Allow unsigned releases'),
			_('Allow installing releases without a usign signature (still verified over HTTPS against sha256sums and sysupgrade -T).'));

		this.status = status;
		this.mainNode = E('div', { 'class': 'ota' });

		return m.render().then(L.bind(function(mapEl) {
			this.renderAll();
			if (!status.error)
				this.handleCheck();
			poll.add(L.bind(this.refresh, this), 3);

			return E([], [
				E('h2', {}, _('Firmware Update')),
				E('div', { 'class': 'cbi-map-descr' },
					_('Downloads, verifies, and flashes Netgear R8000 firmware releases from GitHub while keeping your configuration.')),
				this.mainNode,
				mapEl
			]);
		}, this));
	}
});
