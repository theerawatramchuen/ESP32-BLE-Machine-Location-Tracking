"""Authentication / roles (handoff §8.1: SSO/LDAP with viewer, maintenance, admin).

AUTH_MODE:
  none  – pilot only; everyone gets AUTH_NONE_ROLE
  proxy – behind an SSO reverse proxy (oauth2-proxy / Keycloak / ADFS) that sets
          X-Forwarded-User and X-Forwarded-Groups; groups are mapped to roles
  ldap  – POST /api/auth/login binds to LDAP/AD; a signed session cookie is issued
A static bearer token (ADMIN_API_TOKEN) is accepted in every mode for provisioning tools.
"""
from __future__ import annotations

import hmac
import time
from dataclasses import dataclass

import jwt
from fastapi import Depends, HTTPException, Request

from .config import settings

ROLES = {"viewer": 1, "maintenance": 2, "admin": 3}
COOKIE = "rtls_session"


@dataclass
class User:
    name: str
    role: str


def role_from_groups(groups: list[str]) -> str | None:
    g = {x.strip().lower() for x in groups}
    if settings.role_group_admin.lower() in g:
        return "admin"
    if settings.role_group_maintenance.lower() in g:
        return "maintenance"
    if settings.role_group_viewer.lower() in g:
        return "viewer"
    return None


def issue_session(user: User) -> str:
    if not settings.secret_key:
        raise HTTPException(500, "SECRET_KEY not configured")
    now = int(time.time())
    return jwt.encode({"sub": user.name, "role": user.role, "iat": now,
                       "exp": now + settings.session_hours * 3600}, settings.secret_key, algorithm="HS256")


def current_user(request: Request) -> User:
    authz = request.headers.get("authorization", "")
    if settings.admin_api_token and authz.lower().startswith("bearer "):
        if hmac.compare_digest(authz[7:].strip(), settings.admin_api_token):
            return User("api-token", "admin")
        raise HTTPException(401, "invalid token")

    mode = settings.auth_mode
    if mode == "none":
        return User("anonymous", settings.auth_none_role)
    if mode == "proxy":
        name = request.headers.get(settings.proxy_user_header)
        if not name:
            raise HTTPException(401, "not authenticated")
        raw = request.headers.get(settings.proxy_groups_header, "")
        role = role_from_groups([x for x in raw.replace(";", ",").split(",") if x])
        if not role:
            raise HTTPException(403, "no RTLS role assigned")
        return User(name, role)
    if mode == "ldap":
        tok = request.cookies.get(COOKIE)
        if not tok:
            raise HTTPException(401, "not authenticated")
        try:
            data = jwt.decode(tok, settings.secret_key, algorithms=["HS256"])
        except jwt.PyJWTError:
            raise HTTPException(401, "session expired") from None
        return User(data["sub"], data["role"])
    raise HTTPException(500, f"unknown AUTH_MODE {mode}")


def require(role: str):
    def dep(user: User = Depends(current_user)) -> User:
        if ROLES.get(user.role, 0) < ROLES[role]:
            raise HTTPException(403, f"requires role '{role}'")
        return user
    return dep


def ldap_login(username: str, password: str) -> User:
    """Simple bind as the user, then read memberOf to map groups to a role."""
    import ldap3
    from ldap3.utils.conv import escape_filter_chars

    if not username or not password:
        raise HTTPException(401, "invalid credentials")
    server = ldap3.Server(settings.ldap_url, get_info=ldap3.NONE, connect_timeout=5)
    bind_user = settings.ldap_user_template.format(username=username)
    conn = ldap3.Connection(server, user=bind_user, password=password, auto_bind=False, receive_timeout=10)
    try:
        if not conn.bind():
            raise HTTPException(401, "invalid credentials")
        flt = settings.ldap_user_filter.format(username=escape_filter_chars(username))
        conn.search(settings.ldap_search_base, flt, attributes=["memberOf"])
        groups: list[str] = []
        for e in conn.entries:
            for dn in e.entry_attributes_as_dict.get("memberOf", []):
                cn = dn.split(",", 1)[0]
                groups.append(cn[3:] if cn.upper().startswith("CN=") else cn)
    finally:
        conn.unbind()
    role = role_from_groups(groups)
    if not role:
        raise HTTPException(403, "no RTLS role assigned")
    return User(username, role)
