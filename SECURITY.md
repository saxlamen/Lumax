# Security Policy

## Reporting a vulnerability

Please do not open a public issue for a security problem.

Use GitHub's private vulnerability reporting for this repository: the **Security** tab, then
**Report a vulnerability**. That keeps a report visible only to the maintainer and to collaborators
until the maintainer decides otherwise.

If private reporting is not enabled on the repository yet, open an issue asking for it to be
enabled, or reach the maintainer through their GitHub profile. Do not post the details in a public
issue, pull request or discussion first — a report that is already public cannot be unpublic.

## What is in scope

Lumax is a game stream host. It listens on the local network, pairs with clients, and is configured
through an HTTPS web UI, so the network-facing surface is the part worth the most attention:

- The GameStream and HTTP(S) interfaces in `src/nvhttp.cpp`, `src/confighttp.cpp` and `src/rtsp.cpp`
  — authentication, CSRF protection, and certificate and key handling
- Pairing, credential storage, and the `pkey` and `cert` configuration
- The virtual display and virtual HID paths. These reach into private Apple frameworks and run a
  separate helper process (`vd_helper`), which makes process lifetime, inherited file descriptors
  and entitlements worth reviewing
- Clipboard sync, which moves text between the host and a client
- Anything that lets a remote client influence the host beyond what streaming requires

## What is out of scope

- Problems in upstream Sunshine, in a Moonlight client, or in a third party library. Report those to
  the project that owns them; this fork tracks them through its dependency pins and picks up fixes
  when it rebases.
- A denial of service against a host on your own network, by a client you already control.
- Anything requiring an attacker to already hold administrative access to the host.

## Supported versions

Lumax has not published a release, so there is no supported version line yet. The `main` branch is
what is under development and fixes land there first. Once releases exist, the current release and
the one before it will be listed here.

## Response

This is a maintained fork rather than a funded product, so there is no bug bounty and no guaranteed
response time. Reports are read and triaged; a fix depends on how serious the report is and on
whether the affected code is still present.