# syntax=docker/dockerfile:1
# Build from the project folder: docker build -f docker/web.Dockerfile .

FROM node:24-alpine AS build
WORKDIR /app/frontend
COPY frontend/package.json frontend/package-lock.json ./
RUN npm ci --no-audit --no-fund
COPY docs/platform/openapi.yaml ../docs/platform/openapi.yaml
COPY frontend ./
# Always from the contract, so that pages and API cannot drift apart unnoticed.
RUN npm run types && npm run build

FROM nginx:1.29-alpine
RUN rm /etc/nginx/conf.d/default.conf \
 && sed -i -e '/^user /d' -e 's#/run/nginx.pid#/tmp/nginx.pid#' /etc/nginx/nginx.conf
COPY docker/nginx/dashboard.conf /etc/nginx/conf.d/dashboard.conf
COPY docker/nginx/proxy.conf /etc/nginx/proxy.conf
COPY --from=build /app/frontend/dist /usr/share/nginx/html
# The user that owns the certificate made by the CDN image.
USER 10001
